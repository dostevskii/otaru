# Plan 13b task 1 (P13b-R1, R2): copies Fotufilm's five B&W profiles (via negs) and SpektraLab's Tri-X 400, Multigrade IV RC,
# paper_grades.json and NOTICE.md byte for byte from the pinned commits' blobs, with their licences, and writes the two SOURCE.txt.
param(
    [string]$Negs = 'C:\tmp\spektra-ref\negs',
    [string]$SpektraLab = 'C:\tmp\spektra-ref\SpektraLab'
)
$ErrorActionPreference = 'Stop'

$negsUrl = 'https://github.com/noahhaasis/negs.git'
$negsCommit = '26c903be9064b4fbfd46a8396620ba7e1e9bc1df'
$slUrl = 'https://github.com/JamesQiu2005/SpektraLab.git'
$slCommit = '87de3b6c837f9e21ad67924c50b169b3bacbfc5e'

foreach ($pair in @(@($Negs, $negsCommit), @($SpektraLab, $slCommit))) {
    $head = (git -C $pair[0] rev-parse HEAD).Trim()
    if ($head -ne $pair[1]) { throw "$($pair[0]) is at $head, expected $($pair[1])" }
}

$root = Split-Path $PSScriptRoot -Parent

# Plan 13b task 5: data\spektralab\paper_grades.json is OTARU's refit (tools/fit_paper_grades.cpp; "modified_from") and its SOURCE.txt carries
# the "modified" paragraph; copying again would replace both with SpektraLab's unchanged file. Refuse rather than overwrite.
$grades = Join-Path $root 'data\spektralab\paper_grades.json'
if ((Test-Path $grades) -and ((Get-Content $grades -Raw) -match '"modified_from"')) {
    throw "refusing to run: $grades is the OTARU refit (modified_from) and would be overwritten with SpektraLab's file, and SOURCE.txt's modified paragraph lost. Move the refit aside first if this is intended."
}
$tmp = Join-Path ([IO.Path]::GetTempPath()) 'otaru-copy-bw-data'
New-Item -ItemType Directory -Path $tmp -Force | Out-Null

# Copies <repo>@<commit>:<src> (the blob, no line-ending conversion) to <dst>; returns "sha256  <rel>".
function Copy-Blob([string]$repo, [string]$commit, [string]$src, [string]$dst, [string]$rel) {
    New-Item -ItemType Directory -Path (Split-Path $dst -Parent) -Force | Out-Null
    cmd /c "git -C `"$repo`" cat-file blob ${commit}:$src > `"$dst`""
    if ($LASTEXITCODE -ne 0) { throw "cat-file failed: $src" }
    $want = (git -C $repo rev-parse "${commit}:$src").Trim()
    $got = (git hash-object --no-filters $dst).Trim()
    if ($want -ne $got) { throw "blob mismatch: $src" }
    $sha = (Get-FileHash $dst -Algorithm SHA256).Hash.ToLower()
    return "$sha  $rel"
}
function Write-Lf([string]$path, [string[]]$lines) {
    [IO.File]::WriteAllText($path, ($lines -join "`n") + "`n", [Text.UTF8Encoding]::new($false))
}
$c = [char]0xA9   # (c) as a code point: Windows PowerShell reads this file in the ANSI code page

# Fotufilm
$fotu = Join-Path $root 'data\fotufilm'
if (Test-Path $fotu) { Remove-Item $fotu -Recurse -Force }
$fotuLines = @()
foreach ($s in 'ilford_hp5_plus', 'ilford_fp4_plus', 'ilford_delta_3200', 'kodak_tmax_100', 'fujifilm_acros_100_ii') {
    $fotuLines += Copy-Blob $Negs $negsCommit "data/profiles/$s.json" (Join-Path $fotu "profiles\$s.json") "profiles/$s.json"
}
$fotuLines += Copy-Blob $Negs $negsCommit 'data/FOTUFILM_LICENSE.txt' (Join-Path $fotu 'license\FOTUFILM_LICENSE.txt') 'license/FOTUFILM_LICENSE.txt'
Write-Lf (Join-Path $fotu 'SOURCE.txt') (@(
    "Source repository: $negsUrl"
    "Commit: $negsCommit"
    'Date: 2026-11-09'
    'Files copied unchanged (the commit''s blobs, no line-ending conversion) from data/profiles and data/FOTUFILM_LICENSE.txt.'
    "Profiles $c MUAStudio Inc. (Fotufilm, https://fotufilm.com), converted by negs; CC BY-SA 4.0 + license/FOTUFILM_LICENSE.txt (source, changes and full licence text)."
    'SHA-256 of each file:'
) + $fotuLines)

# SpektraLab
$sl = Join-Path $root 'data\spektralab'
if (Test-Path $sl) { Remove-Item $sl -Recurse -Force }
$slLines = @()
$p = 'engine/resources_product'
foreach ($s in 'kodak_tri_x_400', 'ilford_multigrade_iv_rc') {
    $slLines += Copy-Blob $SpektraLab $slCommit "$p/profiles/$s.json" (Join-Path $sl "profiles\$s.json") "profiles/$s.json"
}
$slLines += Copy-Blob $SpektraLab $slCommit "$p/NOTICE.md" (Join-Path $sl 'NOTICE.md') 'NOTICE.md'
$slLines += Copy-Blob $SpektraLab $slCommit "$p/paper_grades.json" (Join-Path $sl 'paper_grades.json') 'paper_grades.json'
Write-Lf (Join-Path $sl 'SOURCE.txt') (@(
    "Source repository: $slUrl"
    "Commit: $slCommit"
    'Date: 2026-11-14'
    "Files copied unchanged (the commit's blobs, no line-ending conversion) from engine/resources_product."
    "Data $c Hanze Qiu (SpektraLab), GPL-3.0-or-later; NOTICE.md is SpektraLab's own table of where each file comes from."
    'SHA-256 of each file as copied (plan 13b task 3 relists paper_grades.json as modified):'
) + $slLines)

Write-Host 'copied 5 + 1 Fotufilm files and 4 SpektraLab files, blob ids match the pinned commits'
