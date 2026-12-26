# Record swap-return intervals on the actual renderer. A run owns its
# working directory. Captures at 1 and 721 do not enter the measured window.
param(
    [int]$Rounds=6, [int]$Width=1920, [int]$Height=1080,
    [string]$Cases='editor,solar-follow,shadows,pressure',
    [string]$RunId=('paired-'+(Get-Date -Format 'yyyyMMdd-HHmmss')),
    [string]$Root='', [string]$PreviousExe='', [switch]$FixtureCastShadow
)
$ErrorActionPreference='Stop'
$repo=Split-Path $PSScriptRoot
if (!$Root) { $Root=Join-Path $repo 'audit/run/async' }
if ($RunId -notmatch '^[a-zA-Z0-9_-]+$' -or $Rounds -lt 1) {throw "Invalid run parameters"}
$dir=Join-Path $Root $RunId
New-Item -ItemType Directory $dir -ErrorAction Stop | Out-Null
$env:DSH_VFX_VERIFY_WIDTH="$Width"
$env:DSH_VFX_VERIFY_HEIGHT="$Height"
$exe=Join-Path $repo 'x64/Release/text2.exe'
$hash=(Get-FileHash $exe).Hash
$hash | Set-Content "$dir/SHA256.txt"
$env:DSH_PROFILE_SNAPSHOT=$null
$env:DSH_TEST_FIXTURE_CAST_SHADOW = if ($FixtureCastShadow) {'1'} else {'0'}
$env:DSH_TEST_FIXTURE_CAST_SHADOW | Set-Content "$dir/fixture-cast.txt"
if ($PreviousExe) {
    $PreviousExe=(Resolve-Path -LiteralPath $PreviousExe).Path
    $priorHash=(Get-FileHash $PreviousExe).Hash
    $priorHash | Set-Content "$dir/previous-SHA256.txt"
    # Balance order and immediate predecessor over every six rounds.
    $orders='prior,single,threaded','threaded,single,prior','single,threaded,prior','prior,threaded,single','threaded,prior,single','single,prior,threaded'
}
$caseList=$Cases.Split(',')
foreach($case in $caseList) {
    if ($case -notin 'editor','solar-follow','shadows','pressure') { throw "Unknown case $case" }
}
foreach($round in 1..$Rounds) {
    foreach($case in $caseList) {
        $fixture=if($case -eq 'shadows'){'solar-follow'}else{$case}
        $modes=if($round % 2){'single','threaded'}else{'threaded','single'}
        if ($PreviousExe) { $modes=$orders[($round-1)%6].Split(',') }
        foreach($variant in $modes) {
            $mode=$variant
            $program=$exe
            if ($variant -eq 'prior') {
                $mode='threaded'
                $program=$PreviousExe
                if ((Get-FileHash $program).Hash -ne $priorHash) {throw "Previous executable changed"}
            }
            if ((Get-FileHash $exe).Hash -ne $hash) {throw "Executable changed"}
            $id="$case-$round-$variant"
            $work=Join-Path $dir $id
            New-Item -ItemType Directory -Path "$work/out","$work/Log","$work/Saved" -Force | Out-Null
            foreach($folder in 'Content','shaders','Texture','fbx','scene','config'){
                New-Item -ItemType Junction -Path "$work/$folder" -Target "$repo/$folder" | Out-Null
            }
            $ini = if (Test-Path "$repo/audit/run/imgui.ini") { "$repo/audit/run/imgui.ini" } else { "$repo/imgui.ini" }
            Copy-Item $ini "$work/imgui.ini"
            $options=@('--verify-frame-pipeline=production',"--frame-baseline-fixture=$fixture","--frame-run-id=$id","--render-execution=$mode",'--verify-frame-limit=721',("--project=`""+$repo+"`""))
            if($case -eq 'shadows') { $options+='--belt-shadows' }
            $p=Start-Process -FilePath $program -WorkingDirectory $work -ArgumentList $options -WindowStyle Hidden -PassThru -RedirectStandardOutput "$work/out.log" -RedirectStandardError "$work/err.log"
            $null=$p.Handle
            if (!$p.WaitForExit(360000)) { $p.Kill(); throw "$id timeout" }
            $p.WaitForExit()
            $lines=Get-Content "$work/out.log"
            if($p.ExitCode -or !($lines -match 'ProductionSummary published=721 collected=721 swapped=721 outstanding=0 rejected=0')) {throw "$id failed $($p.ExitCode) - $work"}
            if ($PreviousExe -and $variant -ne 'prior' -and !($lines -match "^FrameSurface .*actual=${Width}x${Height}$")) {
                throw "$id actual framebuffer does not match request"
            }
            if ($variant -ne 'prior' -and $fixture -in 'editor','pressure' -and
                !($lines -match "^FrameFixture castShadow=$env:DSH_TEST_FIXTURE_CAST_SHADOW meshes=")) {
                throw "$id wrong mesh shadow flag"
            }
            $frames=@($lines -match '^PresentedFrame ')
            if($frames.Count -ne 721 -or $frames -match 'ownerRebinds=[1-9]' -or !($lines -match "effective=$mode .*fixture=$fixture")) {throw "$id identity"}
            if($fixture -eq 'solar-follow'){
                $expected=[int]($case -eq 'shadows')
                if(!($lines -match 'action=follow-meteor') -or !($lines -match "beltShadows=$expected") -or !($lines -match 'belt=1200 ')){ throw "$id solar fixture" }
            } elseif(!($lines -match 'FrameReplay complete=721 ')) { throw "$id incomplete replay" }
            $samples=foreach($line in $frames) {
                if($line -notmatch 'swapNs=(\d+)') {throw "$id missing clock"}
                [long]$Matches[1]
            }
            $fps=[math]::Round(600e9/($samples[719]-$samples[119]),3)
            $msg="$id $fps $(Get-Date -Format HH:mm:ss)"
            $msg | Add-Content "$dir/done.txt"
            Write-Output $msg
        }
    }
}
