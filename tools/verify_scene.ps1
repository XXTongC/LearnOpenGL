#Requires -Version 5.1
<#
.SYNOPSIS
    Runs the scene-serialization verification modes and fails on any non-passing line.

.DESCRIPTION
verify_pbr.ps1 keeps owning the 34 rendering modes. This script covers all 36 scene and editor
    modes that live in the executable but not in that table (--verify-world-authority is the
    world-authority plan acceptance conductor; see docs/03 and world-authority/docs/06):
        --verify-editor-commands         state identity, save failure/retry, preview and recovery guards
        --verify-editor-box-selection    marquee routing, history, atomic multi-delete and rollback
        --verify-scene-asset-export       canonical output, section/key handling and edited roundtrip
        --verify-scene-asset-load-policy  strict editor/CLI rejection and compatible loads
        --verify-scene-geometry-source   geometry recipe / bounds / archive roundtrip / negative cases
        --verify-scene-path-layer        project root, game:/ paths, atomic write, backups, assets hash
        --verify-scene-asset-roundtrip   SceneAsset v2 text/file roundtrip + unknown section preservation
        --verify-scene-asset-build       SceneAsset -> World build, material/texture/loaded mesh/manifest
        --verify-world-scene-builder     World -> render Scene bridge counts & hierarchy
        --verify-scene-project-root      --project / TEXT2_PROJECT_ROOT & game:/ scene resolution
        --verify-scene-document          SceneDocument new/open/save/dirty lifecycle
        --verify-editor-document         EditorDocument recent/autosave/undo dirty integration
        --verify-editor-file-menu        EditorFileMenu actions & unsaved-changes decisions
        --verify-editor-autosave         EditorAutosave edit/time triggers & crash recovery
        --verify-editor-selection        generation protocol + ordered selection identity model (S01-S04)
        --verify-editor-input            input arbitration (pending click / camera drag) + displayed-frame pick snapshot (S3a)
        --verify-editor-picking          ray/AABB nearest-hit picking, tie-break, Invalid!=Miss, stable instance mapping (S3b)
        --verify-instanced-mesh          instanced mesh VBO lifetime/upload, capacity rejection, CPU views, revision/epoch, slot->stable mapping (F5-V/S11)
        --verify-editor-overlay          selection outline overlay: projection, near-plane clip, screen clip, ordering (S15)
        --verify-editor-pick-perf        CPU pick latency benchmark: 50 objects + 1200 instances, 1000 queries, p95 <= 2 ms gate (FIX-3)
        --verify-editor-gizmo            gizmo layout, handle hit test and drag/apply/undo/redo through the edit command stack (F5-G)
        --verify-scene-document-reload   save -> reopen -> rebuild World/Scene -> camera restore (AC-3)
        --verify-scene-reload-failure    six rejected reload classes leave World/Scene/registry untouched (AC-E5)
        --verify-scene-asset-migration   scene.v1 & scenePackage.v1 -> v2 migration chain (AC-4)
        --verify-scene-asset-negative    strict schema/version/id/parent/cycle/missing-asset negative cases (AC-5)
        --verify-scene-asset-binary      binary archive roundtrip, corruption rejection & 1k-object benchmark
        --verify-scene-generator-solar   [scene.generator.solar] + [scene.camera] rig roundtrip & rebuild (AC-3)
        --verify-scene-ids               [scene.ids] nextAvailable semantics, builder persistentId write-back & migration
        --verify-scene-world-matrix     SceneComponent world matrix -> mirror matrices (absolute, shear kept, no double parent transform)
        --verify-scene-ownership        object/component ownership graph: weak parents, no cycles, release without leaks (F2-6)
        --verify-editor-transform-edit   relative transform commands: apply/undo/redo, gesture merge, hierarchy/shear, save writeback, read-only gate, stale generation (F4-1/F4-2/F4-7)
        --verify-editor-structure        structure commands: create/duplicate/rename/delete/reparent on World, mirror hierarchy, selection prune, undo/redo (F6-2/F6-3)
        --verify-editor-properties       Light/Camera full-field Inspector closure: schema, pending staging, field commands, save writeback, reopen, undo/redo after save, read-only gate, write-failure rollback (F4-4/F4-5/F4-6/F4-7)
        --verify-editor-batch-edit       multi-selection batch editing: one batch command + one Batch record + one undo step, mixed-type groups, read-only gate, invalid input, stale callbacks, selection gate, Esc, failure rollback, save/reopen (F5-6/S14/S15)
        --verify-world-authority         World-authority plan acceptance (V01-V15): editor / render / document / integration track stats lines and aggregate passed=yes
        --verify-world-authority-perf    V15 idle-frame probe (ISS-W14): 300 static frames, no full rebuild / full export, per-frame traversal + child-list copy counts

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_scene.ps1
    powershell -NoProfile -ExecutionPolicy Bypass -File tools\verify_scene.ps1 -SkipBuild
#>
param(
    [string]$Configuration = "Debug",
    [string]$Platform = "x64",
    [switch]$SkipBuild
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot

function Find-MSBuild {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $path = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find "MSBuild\**\Bin\MSBuild.exe" | Select-Object -First 1
        if ($path) { return $path }
    }
    $candidate = "C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe"
    if (Test-Path $candidate) { return $candidate }
    throw "MSBuild not found."
}

$exe = Join-Path $root "$Platform\$Configuration\text2.exe"

if (-not $SkipBuild) {
    $msbuild = Find-MSBuild
    $vcxproj = Join-Path $root "text2.vcxproj"
    Write-Host "[build] $msbuild $vcxproj /p:Configuration=$Configuration /p:Platform=$Platform"
    & $msbuild $vcxproj "/p:Configuration=$Configuration" "/p:Platform=$Platform" /m /v:m /nologo
    if ($LASTEXITCODE -ne 0) { throw "Build failed with exit code $LASTEXITCODE" }
}

if (-not (Test-Path $exe)) { throw "Executable not found: $exe" }

function Invoke-SceneMode {
    param([string]$Mode, [string[]]$ExtraArgs = @())
    # Keep artifacts next to the other verification output.
    $runDir = Join-Path $root "audit\run"
    if (-not (Test-Path $runDir)) { $runDir = $root }
    Write-Host "[run] $exe $Mode $ExtraArgs (cwd $runDir)"
    $previous = Get-Location
    Set-Location $runDir
    $previousErrorAction = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        $output = & $exe $Mode @ExtraArgs 2>&1 | Out-String
    }
    finally {
        $ErrorActionPreference = $previousErrorAction
        Set-Location $previous
    }
    if ($LASTEXITCODE -ne 0) { throw "$Mode $ExtraArgs exited with code $LASTEXITCODE" }
    $output -split "`r?`n" | Where-Object { $_ -match "stats:" } | ForEach-Object { Write-Host "  $_" }
    return $output
}

$failed = $false
$checks = @(
    @{ Mode = "--verify-scene-geometry-source"; Expect = @("Scene geometry source stats:.*passed=yes", "Scene archive roundtrip stats:.*passed=yes", "Scene archive negative stats:.*passed=yes") },
    @{ Mode = "--verify-scene-path-layer"; Expect = @("Scene path layer stats:.*passed=yes") },
    @{ Mode = "--verify-scene-asset-roundtrip"; Expect = @("Scene asset round trip stats:.*passed=yes") },
    @{ Mode = "--verify-scene-asset-build"; Expect = @("Scene asset build stats:.*meshCastShadow=yes.*passed=yes") },
    @{ Mode = "--verify-world-scene-builder"; Expect = @("World scene builder stats:.*passed=yes") },
    @{ Mode = "--verify-scene-project-root"; Expect = @("Scene project root stats:.*passed=yes") },
    @{ Mode = "--verify-scene-document"; Expect = @("Scene document stats:.*passed=yes") },
    @{ Mode = "--verify-editor-document"; Expect = @("Editor document stats:.*passed=yes") },
    @{ Mode = "--verify-editor-file-menu"; Expect = @("Editor file menu stats:.*passed=yes") },
    @{ Mode = "--verify-editor-autosave"; Expect = @("Editor autosave stats:.*passed=yes") },
    @{ Mode = "--verify-editor-selection"; Expect = @("Editor selection stats:.*passed=yes") },
    @{ Mode = "--verify-editor-input"; Expect = @("Editor input router stats:.*passed=yes") },
    @{ Mode = "--verify-editor-picking"; Expect = @("Editor pick stats:.*passed=yes") },
    @{ Mode = "--verify-instanced-mesh"; Expect = @("Instanced mesh stats:.*passed=yes") },
    @{ Mode = "--verify-editor-overlay"; Expect = @("Editor overlay stats:.*passed=yes") },
    @{ Mode = "--verify-editor-pick-perf"; Expect = @("Editor pick perf stats:.*passed=yes") },
    @{ Mode = "--verify-editor-gizmo"; Expect = @("Editor gizmo stats:.*passed=yes") },
    @{ Mode = "--verify-scene-document-reload"; Expect = @("Scene document reload stats:.*passed=yes") },
    @{ Mode = "--verify-scene-reload-failure"; Expect = @("Scene reload failure stats:.*passed=yes") },
    @{ Mode = "--verify-scene-asset-migration"; Expect = @("Scene asset migration stats:.*passed=yes") },
    @{ Mode = "--verify-scene-asset-negative"; Expect = @("Scene asset negative stats:.*passed=yes") },
    @{ Mode = "--verify-scene-asset-binary"; Expect = @("Scene asset binary stats:.*passed=yes") },
    @{ Mode = "--verify-scene-ownership"; Expect = @("Scene ownership stats:.*passed=yes") },
    @{ Mode = "--verify-scene-generator-solar"; Expect = @("Scene generator solar stats:.*passed=yes") },
    @{ Mode = "--verify-scene-ids"; Expect = @("Scene ids stats:.*passed=yes") },
    @{ Mode = "--verify-scene-world-matrix"; Expect = @("Scene world matrix stats:.*passed=yes") },
    @{ Mode = "--verify-editor-transform-edit"; Expect = @("Editor transform edit stats:.*passed=yes") },
    @{ Mode = "--verify-editor-structure"; Expect = @("Editor structure stats:.*passed=yes") },
    @{ Mode = "--verify-editor-properties"; Expect = @("Editor properties stats:.*passed=yes") },
    @{ Mode = "--verify-scene-asset-export"; Expect = @("Scene asset export stats:.*passed=yes") },
    @{ Mode = "--verify-scene-asset-load-policy"; Expect = @("Scene asset load policy stats:.*passed=yes") },
    @{ Mode = "--verify-editor-box-selection"; Expect = @("Editor box selection stats:.*passed=yes") },
    @{ Mode = "--verify-editor-commands"; Expect = @("Editor commands stats:.*passed=yes") },
    @{ Mode = "--verify-editor-batch-edit"; Expect = @("Editor batch edit stats:.*passed=yes") }
    @{ Mode = "--verify-world-authority"; Expect = @("World authority editor stats:.*passed=yes", "World authority render stats:.*passed=yes", "World authority document stats:.*passed=yes", "World authority integration stats:.*passed=yes", "World authority session stats:.*passed=yes", "World authority stats:.*session=yes", "World authority stats:.*passed=yes") },
    @{ Mode = "--verify-world-authority-perf"; Expect = @("World authority perf stats:.*idleFrames=300.*idleStageDelta=0.*idlePublishDelta=0.*idleVersionDelta=0.*idleFullExports=0.*passed=yes") }
)

foreach ($check in $checks) {
    $output = Invoke-SceneMode -Mode $check.Mode
    foreach ($pattern in $check.Expect) {
        if ($output -notmatch $pattern) {
            Write-Host "[fail] missing '$pattern' in $($check.Mode)"
            $failed = $true
        }
    }
}

# V08: reopen the actual files via the application entry point. A successful
# write/read round trip alone cannot detect a mesh dropped by the World builder.
foreach ($stem in @("wa_editor_a03_copy_rename", "wa_a03_shared_material", "wa_a03_deleted_first")) {
    foreach ($suffix in @("", "_delete", "_undo")) {
        if ($stem -eq "wa_a03_deleted_first" -and $suffix -eq "") { continue }
        $scene = "out/$stem$suffix.scene"
        $output = Invoke-SceneMode -Mode "--verify-scene-asset-export" -ExtraArgs @(
            "--strict-scene-load", "--use-world-scene-builder", "--scene=$scene"
        )
        if ($output -notmatch "Scene asset export stats:.*passed=yes") {
            throw "Strict reload failed for $scene"
        }
    }
}

if ($failed) {
    Write-Host "Scene verification: FAILED"
    exit 1
}

Write-Host "Scene verification: passed"
exit 0
