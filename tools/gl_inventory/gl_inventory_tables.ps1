# GL call inventory table generator (M5b-3). ASCII-only; reads gl_calls_raw.csv
# produced by gl_inventory_scan.ps1 and writes gl_inventory_tables.md.
param(
    [string]$Csv = '',
    [string]$OutFile = ''
)
$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrEmpty($Csv)) { $Csv = Join-Path $scriptDir 'gl_calls_raw.csv' }
if ([string]::IsNullOrEmpty($OutFile)) { $OutFile = Join-Path $scriptDir 'gl_inventory_tables.md' }

$catOrder = @('create', 'upload', 'bind', 'draw', 'state', 'readback', 'other', 'delete', 'context')
$catTitle = @{
    create = 'Create / Allocate'; upload = 'Upload / Transfer'; bind = 'Bind / Target'; draw = 'Draw / Dispatch';
    state = 'Pipeline State'; readback = 'Readback / Logs'; other = 'Query / Misc'; delete = 'Delete / Release'; context = 'Context (GLFW/GLAD)'
}

function Get-Category([string]$fn) {
    if ($fn -match '^(glfw|glad)') { return 'context' }
    if ($fn -match '^glDelete') { return 'delete' }
    if ($fn -in @('glGenBuffers','glGenTextures','glGenVertexArrays','glGenFramebuffers','glGenQueries','glGenRenderbuffers','glCreateShader','glCreateProgram')) { return 'create' }
    if ($fn -in @('glBufferData','glBufferSubData','glTexImage2D','glTexImage3D','glTexSubImage2D','glTexImage2DMultisample','glRenderbufferStorage','glGenerateMipmap','glShaderSource')) { return 'upload' }
    if ($fn -match '^glBind' -or $fn -in @('glActiveTexture','glUseProgram','glFramebufferTexture2D','glFramebufferTextureLayer','glFramebufferRenderbuffer')) { return 'bind' }
    if ($fn -in @('glDrawBuffer','glDrawBuffers')) { return 'state' }
    if ($fn -match '^glDraw' -or $fn -in @('glDispatchCompute','glBlitFramebuffer','glMemoryBarrier')) { return 'draw' }
    if ($fn -match '^glGetQueryObject' -or $fn -in @('glReadPixels','glGetBufferSubData','glGetUniformfv','glGetShaderInfoLog','glGetProgramInfoLog')) { return 'readback' }
    if ($fn -eq 'glPixelStorei' -or $fn -match '^glGet' -or $fn -match '^glIs' -or $fn -in @('glCheckFramebufferStatus','glGetError','glFinish')) { return 'other' }
    if ($fn -match '^gl') { return 'state' }
    return 'unclassified'
}

$rows = Import-Csv -LiteralPath $Csv
foreach ($r in $rows) { $r | Add-Member -NotePropertyName Category -NotePropertyValue (Get-Category $r.Fn) -Force }

$sb = New-Object System.Text.StringBuilder
function W([string]$line = '') { [void]$sb.AppendLine($line) }

$total = $rows.Count
$files = @($rows | Group-Object File | Sort-Object @{Expression='Count';Descending=$true}, @{Expression='Name';Descending=$false})
$distinct = @($rows | Group-Object Fn | Sort-Object @{Expression='Count';Descending=$true}, @{Expression='Name';Descending=$false})
W "## A. Overview"
W ''
W "- Calls: **$total**"
W "- Files with calls: **$($files.Count)**"
W "- Distinct functions: **$($distinct.Count)**"
W "- Categories: $($catOrder.Count)"
W ''
W "## B. Category totals"
W ''
W '| Category | Title | Calls | Share | Distinct fns | Top functions |'
W '|---|---|---:|---:|---:|---|'
foreach ($c in $catOrder) {
    $cr = @($rows | Where-Object { $_.Category -eq $c })
    if ($cr.Count -eq 0) { continue }
    $share = ('{0:N1}' -f (100.0 * $cr.Count / $total)) + '%'
    $dfns = @($cr | Group-Object Fn)
    $top = @($dfns | Sort-Object @{Expression='Count';Descending=$true}, @{Expression='Name';Descending=$false} | Select-Object -First 6 | ForEach-Object { "$($_.Name) $($_.Count)" }) -join ', '
    W ('| {0} | {1} | {2} | {3} | {4} | {5} |' -f $c, $catTitle[$c], $cr.Count, $share, $dfns.Count, $top)
}
$unc = @($rows | Where-Object { $_.Category -eq 'unclassified' })
W ''
W ("Unclassified functions: **$($unc.Count)**" + $(if ($unc.Count -gt 0) { ' -> ' + ((@($unc | Group-Object Fn | ForEach-Object { $_.Name })) -join ', ') } else { '' }))
W ''

W "## C. File x Category matrix"
W ''
W ('| File | Total | ' + (($catOrder | ForEach-Object { $_ }) -join ' | ') + ' |')
W ('|---|---:|' + (($catOrder | ForEach-Object { '---:' }) -join '|') + '|')
foreach ($f in $files) {
    $fr = @($rows | Where-Object { $_.File -eq $f.Name })
    $cells = @()
    foreach ($c in $catOrder) {
        $n = @($fr | Where-Object { $_.Category -eq $c }).Count
        if ($n -gt 0) { $cells += "$n" } else { $cells += '.' }
    }
    W ('| {0} | {1} | {2} |' -f $f.Name, $f.Count, ($cells -join ' | '))
}
W ''

W "## D. Top-20 call sites per category"
W ''
W 'Ordering: files by call count in the category (descending), then file path, then line.'
W ''
foreach ($c in $catOrder) {
    $cr = @($rows | Where-Object { $_.Category -eq $c })
    if ($cr.Count -eq 0) { continue }
    W "### $c ($($catTitle[$c])) - $($cr.Count) calls"
    W ''
    $perFile = @($cr | Group-Object File | Sort-Object @{Expression='Count';Descending=$true}, @{Expression='Name';Descending=$false})
    $rank = @{}
    $rankName = @{}
    for ($i = 0; $i -lt $perFile.Count; $i++) { $rank[$perFile[$i].Name] = $perFile[$i].Count; $rankName[$perFile[$i].Name] = $i }
    $ordered = @($cr | Sort-Object @{Expression={ $rankName[$_.File] }}, @{Expression={ [int]$_.Line } })
    $take = [Math]::Min(20, $ordered.Count)
    for ($i = 0; $i -lt $take; $i++) {
        $r = $ordered[$i]
        W ('{0}. `{1}:{2}` `{3}`' -f ($i + 1), $r.File, $r.Line, $r.Fn)
    }
    if ($ordered.Count -gt $take) {
        W ''
        W ("_showing $take of $($ordered.Count) sites; files represented here (category calls): " + ((@($perFile | ForEach-Object { "$($_.Name) ($($_.Count))" })) -join ', ') + '_')
    }
    W ''
}

[System.IO.File]::WriteAllText($OutFile, $sb.ToString(), (New-Object System.Text.UTF8Encoding($false)))
"wrote $OutFile ($($sb.Length) chars); calls=$total files=$($files.Count) distinct=$($distinct.Count) unclassified=$($unc.Count)"
