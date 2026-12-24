param(
    [string]$RepoRoot = '',
    [string]$OutDir = '',
    [switch]$WriteMarkdown
)

# GL call inventory (M5b-3). Scans production C++ sources, strips comments and
# string/char literals with a small state machine, then counts GL function
# invocations per category and per file. Excluded: third_party/, renderer/rhi/
# (the RHI boundary), generated/runtime output directories (out/, x64/, build/),
# audit/ and Saved/.
$ErrorActionPreference = 'Stop'
$scriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
if ([string]::IsNullOrEmpty($RepoRoot)) {
    $RepoRoot = (Resolve-Path (Join-Path $scriptDir '..\..')).Path
}
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = $scriptDir
}

$includeDirs = @('application', 'camera', 'engine', 'framebuffer', 'framework', 'legacy', 'light', 'materials', 'mesh', 'renderer', 'scene', 'tools', 'wrapper')
$exts = @('.cpp', '.h', '.hpp', '.c', '.cc')

$files = @()
foreach ($d in $includeDirs) {
    $p = Join-Path $RepoRoot $d
    if (Test-Path -LiteralPath $p) {
        $files += Get-ChildItem -LiteralPath $p -Recurse -File | Where-Object { $exts -contains $_.Extension }
    }
}
$files += Get-ChildItem -LiteralPath $RepoRoot -File | Where-Object { $exts -contains $_.Extension }
$files = @($files | Sort-Object FullName -Unique)

function Get-RelativePath([string]$full) {
    $root = $RepoRoot.TrimEnd('\') + '\'
    if ($full.StartsWith($root, [System.StringComparison]::OrdinalIgnoreCase)) {
        return $full.Substring($root.Length).Replace('\', '/')
    }
    return $full.Replace('\', '/')
}

function Strip-Cpp([string]$text) {
    $chars = $text.ToCharArray()
    $n = $chars.Length
    $out = New-Object char[] $n
    $state = 0  # 0 normal, 1 line comment, 2 block comment, 3 string, 4 char
    $i = 0
    while ($i -lt $n) {
        $c = $chars[$i]
        $next = if ($i + 1 -lt $n) { $chars[$i + 1] } else { [char]0 }
        if ($state -eq 0) {
            if ($c -eq '/' -and $next -eq '/') { $out[$i] = ' '; $out[$i + 1] = ' '; $state = 1; $i += 2; continue }
            if ($c -eq '/' -and $next -eq '*') { $out[$i] = ' '; $out[$i + 1] = ' '; $state = 2; $i += 2; continue }
            if ($c -eq '"') { $out[$i] = ' '; $state = 3; $i++; continue }
            if ($c -eq [char]39) { $out[$i] = ' '; $state = 4; $i++; continue }
            $out[$i] = $c
            $i++
            continue
        }
        if ($state -eq 1) {
            if ($c -eq [char]10) { $out[$i] = $c; $state = 0 } else { $out[$i] = ' ' }
            $i++
            continue
        }
        if ($state -eq 2) {
            if ($c -eq '*' -and $next -eq '/') { $out[$i] = ' '; $out[$i + 1] = ' '; $state = 0; $i += 2; continue }
            if ($c -eq [char]10) { $out[$i] = $c } else { $out[$i] = ' ' }
            $i++
            continue
        }
        if ($state -eq 3 -or $state -eq 4) {
            $quote = if ($state -eq 3) { [char]34 } else { [char]39 }
            if ($c -eq '\') {
                $out[$i] = ' '
                if ($i + 1 -lt $n) {
                    if ($chars[$i + 1] -eq [char]10) { $out[$i + 1] = [char]10 } else { $out[$i + 1] = ' ' }
                    $i += 2
                } else { $i++ }
                continue
            }
            if ($c -eq $quote) { $out[$i] = ' '; $state = 0; $i++; continue }
            if ($c -eq [char]10) { $out[$i] = $c; $state = 0; $i++; continue }
            $out[$i] = ' '
            $i++
            continue
        }
        $i++
    }
    return (-join $out)
}

function Get-LineNumber([int[]]$lineStarts, [int]$index) {
    # lineStarts holds the index of the first char of each line (0-based).
    $lo = 0
    $hi = $lineStarts.Length - 1
    while ($lo -lt $hi) {
        $mid = [int][math]::Floor(($lo + $hi + 1) / 2)
        if ($lineStarts[$mid] -le $index) { $lo = $mid } else { $hi = $mid - 1 }
    }
    return ($lo + 1)
}

$rx = [regex]'(?<![A-Za-z0-9_])(?<fn>gl[A-Z][A-Za-z0-9]*|glfw[A-Z][A-Za-z0-9]*|glad[A-Z][A-Za-z0-9]*)\s*\('
$records = New-Object System.Collections.Generic.List[object]

foreach ($f in $files) {
    $rel = Get-RelativePath $f.FullName
    if ($rel -match '^renderer/rhi/') { continue }
    $bytes = [System.IO.File]::ReadAllBytes($f.FullName)
    try {
        $utf8 = New-Object System.Text.UTF8Encoding($false, $true)
        $text = $utf8.GetString($bytes)
    } catch {
        $gbk = [System.Text.Encoding]::GetEncoding(936)
        $text = $gbk.GetString($bytes)
    }
    if ($text.Length -gt 0 -and $text[0] -eq [char]0xFEFF) { $text = $text.Substring(1) }
    $stripped = Strip-Cpp $text
    $lineStarts = New-Object System.Collections.Generic.List[int]
    $lineStarts.Add(0)
    for ($k = 0; $k -lt $stripped.Length; $k++) {
        if ($stripped[$k] -eq [char]10) { $lineStarts.Add($k + 1) }
    }
    $lineArr = $lineStarts.ToArray()
    $ms = $rx.Matches($stripped)
    foreach ($m in $ms) {
        $fn = $m.Groups['fn'].Value
        $line = Get-LineNumber $lineArr $m.Index
        $records.Add([pscustomobject]@{ File = $rel; Line = $line; Fn = $fn })
    }
}

$records | Sort-Object File, Line | Export-Csv -LiteralPath (Join-Path $OutDir 'gl_calls_raw.csv') -NoTypeInformation -Encoding UTF8

"total calls: $($records.Count); files with calls: $((($records | Group-Object File).Count))"
"--- function totals ---"
$records | Group-Object Fn | Sort-Object Count -Descending | ForEach-Object { "{0}`t{1}" -f $_.Name, $_.Count }
