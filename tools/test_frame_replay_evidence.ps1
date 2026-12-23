param([string]$ModulePath = (Join-Path $PSScriptRoot 'frame_replay_evidence.psm1'))
$ErrorActionPreference = 'Stop'
Import-Module $ModulePath -Force
$dir = Join-Path ([IO.Path]::GetTempPath()) ('frame-replay-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $dir | Out-Null
try {
    $csv = Join-Path $dir 'replay.csv'
    $started = [DateTime]::UtcNow.AddSeconds(-1)
    $header = 'frameId,tick,nodes,animated,stableIdFirst,stableIdLast,stableIdDigest,poseDigest,action,dragCommits,dragTargetId,dragX,dragY,dragZ,cameraX,cameraY,cameraZ,cameraFov,cameraAspect,opaqueDraws,cameraRejected,visibleEffects,activeEffects,vfxDraws,vfxSeeds'
    $editorRows = @(
        '1,0,128,1,1,128,5905408802828188069,3526829183,drag-begin,0,56,-0.493333,-0.5,-1,0,0,16,50,1.77778,128,0,0,0,0,',
        '2,1,128,1,1,128,5905408802828188069,3526829184,drag-update,0,56,-0.486667,-0.5,-1,0,0,16,50,1.77778,128,0,0,0,0,'
    )
    $pressureRows = @(
        '1,0,4096,256,1,4096,16309214254408098261,4,animate,0,,,,,0,0,104,50,1.77778,4096,0,4,4,8,1297|1314|1331|1348',
        '2,1,4096,256,1,4096,16309214254408098261,5,animate,0,,,,,0,0,104,50,1.77778,4096,0,4,4,8,1297|1314|1331|1348'
    )
    function Check-Replay([string]$Case, [string]$Fixture, [string[]]$Rows,
        [string]$Expected, [switch]$Stale) {
        [IO.File]::WriteAllLines($csv, [string[]](@($header) + $Rows))
        if ($Stale) { [IO.File]::SetLastWriteTimeUtc($csv, $started.AddSeconds(-60)) }
        $result = Test-FrameReplayEvidence -Path $csv -StartedUtc $started -ExpectedFrames 2 -Fixture $Fixture
        if ($result.Code -cne $Expected) {
            throw "$Case expected $Expected but got $($result.Code): $($result.Detail)"
        }
        Write-Host "FrameReplayEvidence case=$Case passed=yes"
    }
    Check-Replay 'editor-valid' editor $editorRows 'Ok'
    Check-Replay 'pressure-valid' pressure $pressureRows 'Ok'
    Check-Replay 'stale' editor $editorRows 'StaleReplay' -Stale
    Check-Replay 'frame-count' editor @($editorRows[0]) 'ReplayCount'
    Check-Replay 'frame-order' editor @($editorRows[0],$editorRows[0]) 'ReplaySequence'
    Check-Replay 'missing-draws' editor @($editorRows[0].Replace(',128,0,0,0,0,',',127,0,0,0,0,'),$editorRows[1]) 'ReplayDrawCount'
    Check-Replay 'missing-vfx' pressure @($pressureRows[0].Replace(',4,4,8,',',3,4,8,'),$pressureRows[1]) 'ReplayEffects'
    Check-Replay 'motion-count' pressure @($pressureRows[0].Replace(',256,',',255,'),$pressureRows[1]) 'ReplayLayout'
    Check-Replay 'stable-id' pressure @($pressureRows[0].Replace('16309214254408098261','16309214254408098262'),$pressureRows[1]) 'ReplayLayout'
    Check-Replay 'drag-action' editor @($editorRows[0].Replace('drag-begin','drag-end'),$editorRows[1]) 'ReplayDrag'
    Check-Replay 'drag-position' editor @($editorRows[0].Replace('-0.493333','-0.5'),$editorRows[1]) 'ReplayDrag'
    Check-Replay 'camera-nan' pressure @($pressureRows[0].Replace(',104,50,',',NaN,50,'),$pressureRows[1]) 'ReplayCamera'
    Check-Replay 'stationary-pose' pressure @($pressureRows[0],$pressureRows[1].Replace(',5,animate',',4,animate')) 'ReplayMotion'
    Check-Replay 'seed-change' pressure @($pressureRows[0].Replace('1297|1314','1298|1314'),$pressureRows[1]) 'ReplayEffects'
}
finally {
    if (Test-Path -LiteralPath $csv) { Remove-Item -LiteralPath $csv }
    Remove-Item -LiteralPath $dir
}
