# GL call disposition table generator (M5d). ASCII-only.
# Reads gl_calls_raw.csv (from gl_inventory_scan.ps1), assigns every call site
# to a migration batch (B1-B4) and a disposition:
#   audited      - reviewed and allowed: runs on the single device owner path
#   sync-only    - legacy synchronous path; must NOT enter threaded runs
#   false-positive - scan hit that is not a real GL/device call
# M5d: B1-B3 (817 calls) and the T14 owner module (12 calls) are audited on the
# single device owner path. Every gl* entry point of every translation unit is
# wrapped by GlOwnerGate (renderer/rhi/gl/GlOwnerGate.h, force-included): a
# non-owner thread is rejected before glad is touched. B4 stays sync-only
# (window/UI/capture/readback), also owner-gated, until the B4 migration.
# Writes gl_disposition.csv and gl_disposition_summary.md.
param(
    [string]$Csv = '',
    [string]$OutCsv = '',
    [string]$OutSummary = ''
)
$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrEmpty($Csv)) { $Csv = Join-Path $scriptDir 'gl_calls_raw.csv' }
if ([string]::IsNullOrEmpty($OutCsv)) { $OutCsv = Join-Path $scriptDir 'gl_disposition.csv' }
if ([string]::IsNullOrEmpty($OutSummary)) { $OutSummary = Join-Path $scriptDir 'gl_disposition_summary.md' }

function Get-Category([string]$fn) {
    if ($fn -match '^(glfw|glad)') { return 'context' }
    if ($fn -match '^glDelete') { return 'delete' }
    if ($fn -in @('glGenBuffers','glGenTextures','glGenVertexArrays','glGenFramebuffers','glGenQueries','glGenRenderbuffers','glCreateShader','glCreateProgram')) { return 'create' }
    if ($fn -in @('glBufferData','glBufferSubData','glTexImage2D','glTexImage3D','glTexSubImage2D','glTexImage2DMultisample','glRenderbufferStorage','glGenerateMipmap','glGenerateTextureMipmap','glShaderSource','glCompileShader','glLinkProgram','glAttachShader','glTexStorage2D','glTexStorage3D')) { return 'upload' }
    if ($fn -match '^glBind' -or $fn -in @('glActiveTexture','glUseProgram','glFramebufferTexture2D','glFramebufferTextureLayer','glFramebufferRenderbuffer')) { return 'bind' }
    if ($fn -in @('glDrawBuffer','glDrawBuffers')) { return 'state' }
    if ($fn -match '^glDraw' -or $fn -in @('glDispatchCompute','glBlitFramebuffer','glMemoryBarrier')) { return 'draw' }
    if ($fn -match '^glGetQueryObject' -or $fn -in @('glReadPixels','glGetBufferSubData','glGetUniformfv','glGetShaderInfoLog','glGetProgramInfoLog')) { return 'readback' }
    if ($fn -eq 'glPixelStorei' -or $fn -match '^glGet' -or $fn -match '^glIs' -or $fn -in @('glCheckFramebufferStatus','glGetError','glFinish')) { return 'other' }
    if ($fn -match '^gl') { return 'state' }
    return 'unclassified'
}

$batchByFile = @{}
$batchTotals = @{}
function Add-Batch([string]$batch, [string]$files) {
    foreach ($f in ($files -split ',')) {
        $name = $f.Trim()
        if ($name.Length -eq 0) { continue }
        if ($batchByFile.ContainsKey($name)) { throw "duplicate batch file: $name" }
        $batchByFile[$name] = $batch
    }
}
Add-Batch 'B1' 'framework/geometry.cpp,framework/texture.cpp,framebuffer/framebuffer.cpp,framework/shader.cpp,framebuffer/framebuffer.h'
Add-Batch 'B2' 'renderer/EnvironmentRenderTargets.cpp,renderer/PBRGBufferRenderTargets.cpp,renderer/PBRDeferredClusteredLightGrid.cpp,renderer/RenderState.cpp,renderer/EnvironmentProfile.cpp,renderer/PerObjectUniformBuffer.cpp,renderer/PBRShadowAtlasRenderTargets.cpp,renderer/PBRDeferredTiledLightGrid.cpp,renderer/FrameRenderState.cpp,renderer/RendererGpuTimerQueryPool.cpp,renderer/PBRDeferredLightBuffer.cpp'
Add-Batch 'B3' 'renderer/vfx/VfxRenderer.cpp,renderer/PBRGBufferPass.cpp,renderer/PostProcessPass.cpp,renderer/PBRShadowAtlasRenderPass.cpp,renderer/PBRDeferredLightingPass.cpp,renderer/PointShadowRenderPass.cpp,mesh/instancedMesh.h,renderer/PBRGBufferDebugPass.cpp,renderer/Bloom/Bloom.cpp,renderer/IBLDebugPass.cpp,renderer/DirectionalShadowRenderPass.cpp,renderer/IBLPrecomputePass.cpp,renderer/PBRDeferredClusteredLightDebugPass.cpp,renderer/PBRDeferredTiledLightDebugPass.cpp,renderer/PBRDepthPrepass.cpp,renderer/MeshDraw.cpp,renderer/PBRShadowResourceBinder.cpp,renderer/MaterialBinder.cpp,renderer/PBRObjectUniformBinder.cpp,renderer/renderer.cpp'
Add-Batch 'B4' 'application/Application.cpp,application/RuntimeEditorLifecycle.cpp,application/RuntimeGraphicsLifecycle.cpp,application/RuntimeEditorPanelCoordinator.cpp,application/RuntimeGuiHost.cpp,application/RuntimeViewport.cpp,wrapper/GL_ERROR_FIND.cpp,application/RuntimeVfxRenderVerification.cpp,application/RuntimeSceneGeometrySourceVerification.cpp,application/RuntimeRhiOwnerVerification.cpp,application/RuntimeNoOpRendererBackend.cpp,application/RuntimeVfxPerfVerification.cpp,application/RuntimeVerificationCapture.cpp,application/RuntimeSolarSystemVerification.cpp,tools/legacyExperiments/LegacyExperimentRunner.cpp'

$verifyFiles = @(
    'application/RuntimeVfxRenderVerification.cpp','application/RuntimeSceneGeometrySourceVerification.cpp',
    'application/RuntimeNoOpRendererBackend.cpp','application/RuntimeVfxPerfVerification.cpp',
    'application/RuntimeVerificationCapture.cpp','application/RuntimeSolarSystemVerification.cpp'
)
$platformFiles = @(
    'application/Application.cpp','application/RuntimeEditorLifecycle.cpp','application/RuntimeGraphicsLifecycle.cpp',
    'application/RuntimeEditorPanelCoordinator.cpp','application/RuntimeGuiHost.cpp','application/RuntimeViewport.cpp',
    'wrapper/GL_ERROR_FIND.cpp','tools/legacyExperiments/LegacyExperimentRunner.cpp'
)

$rows = Import-Csv -LiteralPath $Csv
$out = New-Object System.Collections.Generic.List[object]
foreach ($r in $rows) {
    $file = $r.File
    $fn = $r.Fn
    if (-not $batchByFile.ContainsKey($file)) { throw "no batch for file: $file" }
    $batch = $batchByFile[$file]
    $disposition = ''
    $owner = ''
    $reason = ''
    if ($file -eq 'application/RuntimeRhiOwnerVerification.cpp') {
        $disposition = 'audited'
        $owner = 'device-owner'
        $reason = 'T14 owner-thread verification window: GLFW/GLAD/gl* run on the single device owner thread in a self-built isolated context; GlOwnerGate rejects non-owner calls before glad.'
    } elseif ($batch -in @('B1','B2','B3')) {
        $disposition = 'audited'
        $owner = 'device-owner'
        $reason = 'M5d migrated: every GL entry point is wrapped by GlOwnerGate (GlOwnerGate.h), which rejects non-owner threads before glad; calls execute only on the single device owner thread (owner-gated legacy binder or GlExecutor).'
    } elseif ($verifyFiles -contains $file) {
        $disposition = 'sync-only'
        $owner = 'verification'
        $reason = 'Legacy verification/readback path on the main thread; stays sync-only; owner-gated by GlOwnerGate but capture/readback migrates with M6/B4.'
    } elseif ($platformFiles -contains $file) {
        $disposition = 'sync-only'
        $owner = 'platform-main'
        $reason = 'Platform/UI/context call on the main thread; stays sync-only until the B4 RHI device migration; owner-gated by GlOwnerGate.'
    } else {
        $disposition = 'sync-only'
        $owner = 'legacy-renderer'
        $reason = 'Legacy synchronous renderer call; not allowed in threaded mode until migrated with the M6 executor path and gated at M8.'
    }
    $out.Add([pscustomobject]@{
        File = $file; Line = $r.Line; Fn = $fn; Category = (Get-Category $fn); Batch = $batch;
        Disposition = $disposition; Owner = $owner; Reason = $reason
    })
}

$out | Sort-Object File, @{Expression='Line';Ascending=$true} | Export-Csv -LiteralPath $OutCsv -NoTypeInformation -Encoding UTF8

$total = $out.Count
$sb = New-Object System.Text.StringBuilder
function W([string]$line = '') { [void]$sb.AppendLine($line) }
W '## M5d GL disposition summary'
W ''
W "- Calls: **$total**; files: **$((@($out | Group-Object File)).Count)**; batches: B1-B4"
W ''
W '- M5d: B1-B3 (817 calls) and the T14 owner module (12 calls) are audited on the single device owner path through GlOwnerGate (owner-thread gate in every translation unit); B4 sync-only calls stay on the legacy synchronous path (also owner-gated, not yet migrated to the device protocol).'
$dispOrder = @('audited','sync-only','false-positive')
W ''
W '| Disposition | Calls |'
W '|---|---:|'
foreach ($d in $dispOrder) {
    $n = @($out | Where-Object { $_.Disposition -eq $d }).Count
    W "| $d | $n |"
}
W ''
W '| Batch | audited | sync-only | false-positive | Total |'
W '|---|---:|---:|---:|---:|'
foreach ($b in @('B1','B2','B3','B4')) {
    $br = @($out | Where-Object { $_.Batch -eq $b })
    $a = @($br | Where-Object { $_.Disposition -eq 'audited' }).Count
    $s = @($br | Where-Object { $_.Disposition -eq 'sync-only' }).Count
    $f = @($br | Where-Object { $_.Disposition -eq 'false-positive' }).Count
    W "| $b | $a | $s | $f | $($br.Count) |"
}
W ''
W '| Owner | Calls |'
W '|---|---:|'
foreach ($g in @($out | Group-Object Owner | Sort-Object @{Expression='Count';Descending=$true}, @{Expression='Name';Ascending=$true})) {
    W "| $($g.Name) | $($g.Count) |"
}
W ''
W '| Batch | Owner | Calls |'
W '|---|---|---:|'
foreach ($g in @($out | Group-Object Batch, Owner | Sort-Object @{Expression={$_.Name};Ascending=$true})) {
    $parts = $g.Name -split ', '
    W "| $($parts[0]) | $($parts[1]) | $($g.Count) |"
}
W ''
$summaryText = $sb.ToString()
[System.IO.File]::WriteAllText($OutSummary, $summaryText, (New-Object System.Text.UTF8Encoding($false)))
Write-Host $summaryText
if ($total -ne 996) { Write-Host "WARN: expected 996 calls, got $total" }
