function Test-FrameReplayEvidence {
    [CmdletBinding()]
    param(
        [Parameter(Mandatory)][string]$Path,
        [Parameter(Mandatory)][datetime]$StartedUtc,
        [Parameter(Mandatory)][int]$ExpectedFrames,
        [Parameter(Mandatory)][ValidateSet('editor','pressure')][string]$Fixture
    )
    function ReplayResult([string]$Code, [string]$Detail = '') {
        [pscustomobject]@{ Code = $Code; Detail = $Detail }
    }
    function Read-FiniteDouble([string]$Value) {
        $number = 0.0
        if (![double]::TryParse($Value, [Globalization.NumberStyles]::Float,
                [Globalization.CultureInfo]::InvariantCulture, [ref]$number) -or
            [double]::IsInfinity($number) -or [double]::IsNaN($number)) {
            return $null
        }
        return $number
    }

    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return (ReplayResult 'MissingReplay' $Path) }
    if ((Get-Item -LiteralPath $Path).LastWriteTimeUtc -lt $StartedUtc.ToUniversalTime()) {
        return (ReplayResult 'StaleReplay' $Path)
    }
    $expectedHeader = 'frameId,tick,nodes,animated,stableIdFirst,stableIdLast,stableIdDigest,poseDigest,action,dragCommits,dragTargetId,dragX,dragY,dragZ,cameraX,cameraY,cameraZ,cameraFov,cameraAspect,opaqueDraws,cameraRejected,visibleEffects,activeEffects,vfxDraws,vfxSeeds'
    $header = Get-Content -LiteralPath $Path -Encoding UTF8 -TotalCount 1
    if ($header -cne $expectedHeader) { return (ReplayResult 'ReplayHeader' $header) }
    $rows = @(Import-Csv -LiteralPath $Path -Encoding UTF8)
    if ($ExpectedFrames -le 0 -or $rows.Count -ne $ExpectedFrames) {
        return (ReplayResult 'ReplayCount' "expected=$ExpectedFrames actual=$($rows.Count)")
    }

    $pressure = $Fixture -ceq 'pressure'
    $objectCount = if ($pressure) { 4096 } else { 128 }
    $animated = if ($pressure) { 256 } else { 1 }
    # FNV-1a over each source ID 1...N, serialized as little-endian uint32.
    # Constants computed independently from the ordered integer sequence.
    $stableDigest = if ($pressure) { '16309214254408098261' } else { '5905408802828188069' }
    $cameraZ = if ($pressure) { 104.0 } else { 16.0 }
    $previousPose = ''
    $initialAspect = $null
    for ($index = 0; $index -lt $rows.Count; ++$index) {
        $frame = $index + 1
        $row = $rows[$index]
        if ($row.frameId -cne [string]$frame -or $row.tick -cne [string]$index) {
            return (ReplayResult 'ReplaySequence' "frame=$frame")
        }
        if ($row.nodes -cne [string]$objectCount -or $row.animated -cne [string]$animated -or
            $row.stableIdFirst -cne '1' -or $row.stableIdLast -cne [string]$objectCount -or
            $row.stableIdDigest -cne $stableDigest) {
            return (ReplayResult 'ReplayLayout' "frame=$frame")
        }
        [uint64]$pose = 0
        if (![uint64]::TryParse($row.poseDigest, [ref]$pose) -or $pose -eq 0 -or
            $row.poseDigest -ceq $previousPose) {
            return (ReplayResult 'ReplayMotion' "frame=$frame")
        }
        $previousPose = $row.poseDigest
        $x = Read-FiniteDouble $row.cameraX
        $y = Read-FiniteDouble $row.cameraY
        $z = Read-FiniteDouble $row.cameraZ
        $fov = Read-FiniteDouble $row.cameraFov
        $aspect = Read-FiniteDouble $row.cameraAspect
        if ($null -eq $x -or $null -eq $y -or $null -eq $z -or $null -eq $fov -or $null -eq $aspect -or
            $x -ne 0 -or $y -ne 0 -or $z -ne $cameraZ -or $fov -ne 50 -or $aspect -le 0) {
            return (ReplayResult 'ReplayCamera' "frame=$frame")
        }
        if ($null -eq $initialAspect) { $initialAspect = $aspect }
        if ($aspect -ne $initialAspect) { return (ReplayResult 'ReplayCamera' "changed aspect at frame=$frame") }
        if ($row.opaqueDraws -cne [string]$objectCount -or $row.cameraRejected -cne '0') {
            return (ReplayResult 'ReplayDrawCount' "frame=$frame")
        }
        if ($pressure) {
            $vfxDraws = 0
            if ($row.visibleEffects -cne '4' -or $row.activeEffects -cne '4' -or
                ![int]::TryParse($row.vfxDraws, [ref]$vfxDraws) -or $vfxDraws -le 0 -or
                $row.vfxSeeds -cne '1297|1314|1331|1348') {
                return (ReplayResult 'ReplayEffects' "frame=$frame")
            }
            if ($row.action -cne 'animate' -or $row.dragCommits -cne '0' -or
                $row.dragTargetId -or $row.dragX -or $row.dragY -or $row.dragZ) {
                return (ReplayResult 'ReplayDrag' "unexpected drag at frame=$frame")
            }
        } else {
            if ($row.activeEffects -cne '0' -or $row.visibleEffects -cne '0' -or
                $row.vfxDraws -cne '0' -or $row.vfxSeeds) {
                return (ReplayResult 'ReplayEffects' "unexpected effects at frame=$frame")
            }
            $step = $index % 60
            $period = [int][math]::Floor($index / 60.0)
            $commits = [int][math]::Floor($frame / 60.0)
            $action = if ($step -eq 0) { 'drag-begin' } elseif ($step -eq 59) { 'drag-end' } else { 'drag-update' }
            $phase = ($step + 1) / 60.0
            $offset = if ($period % 2 -eq 0) { 0.4 * $phase } else { 0.4 * (1.0 - $phase) }
            $dragX = Read-FiniteDouble $row.dragX
            $dragY = Read-FiniteDouble $row.dragY
            $dragZ = Read-FiniteDouble $row.dragZ
            if ($row.dragTargetId -cne '56' -or $row.action -cne $action -or
                $row.dragCommits -cne [string]$commits -or $null -eq $dragX -or
                $null -eq $dragY -or $null -eq $dragZ -or
                [math]::Abs($dragX - (-0.5 + $offset)) -gt 1e-6 -or
                $dragY -ne -0.5 -or $dragZ -ne -1.0) {
                return (ReplayResult 'ReplayDrag' "frame=$frame")
            }
        }
    }
    return (ReplayResult 'Ok' "$Fixture frames=$ExpectedFrames")
}
Export-ModuleMember -Function Test-FrameReplayEvidence
