# Plan 15d task 1 (P15d-R1..R4): copies the 54 negs profiles that data/spektrafilm, data/fotufilm and data/spektralab do not have, negs'
# neutral-filter DB, its grain / coupler preset TOMLs and its licence / changelog files into data/negs, byte for byte from the pinned
# commit's blobs, and writes data/negs/SOURCE.txt. The 36 other negs profiles are byte-identical to ours and are not copied (P15d-R3).
param(
    [string]$Negs = 'C:\tmp\spektra-ref\negs-91bf26d'
)
$ErrorActionPreference = 'Stop'

$negsUrl = 'https://github.com/noahhaasis/negs.git'
$negsCommit = '91bf26d8420ce77f8a6cd957af82519fdc088b91'

$head = (git -C $Negs rev-parse HEAD).Trim()
if ($head -ne $negsCommit) { throw "$Negs is at $head, expected $negsCommit" }

$root = Split-Path $PSScriptRoot -Parent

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

# The profiles we do not have yet: negs data/profiles stems that none of our three folders has.
$have = @{}
foreach ($d in 'spektrafilm', 'fotufilm', 'spektralab') {
    Get-ChildItem (Join-Path $root "data\$d\profiles") -Filter *.json | ForEach-Object { $have[$_.BaseName] = $true }
}
$all = git -C $Negs ls-tree --name-only "${negsCommit}:data/profiles"
if ($LASTEXITCODE -ne 0) { throw 'ls-tree failed' }
$stocks = @($all | Where-Object { $_ -like '*.json' } | ForEach-Object { $_ -replace '\.json$', '' } | Where-Object { -not $have[$_] } | Sort-Object)
$others = @($all | Where-Object { $_ -like '*.json' }).Count - $stocks.Count
if ($stocks.Count -ne 54) { throw "expected 54 new profiles, found $($stocks.Count)" }
if ($others -ne 36) { throw "expected 36 shared profiles, found $others" }

$dst = Join-Path $root 'data\negs'
if (Test-Path $dst) { Remove-Item $dst -Recurse -Force }
$lines = @()
foreach ($s in $stocks) {
    $lines += Copy-Blob $Negs $negsCommit "data/profiles/$s.json" (Join-Path $dst "profiles\$s.json") "profiles/$s.json"
}
$lines += Copy-Blob $Negs $negsCommit 'data/filters/neutral_print_filters.json' (Join-Path $dst 'filters\neutral_print_filters.json') 'filters/neutral_print_filters.json'
$lines += Copy-Blob $Negs $negsCommit 'data/presets/grain.toml' (Join-Path $dst 'presets\grain.toml') 'presets/grain.toml'
$lines += Copy-Blob $Negs $negsCommit 'data/presets/couplers.toml' (Join-Path $dst 'presets\couplers.toml') 'presets/couplers.toml'
$lines += Copy-Blob $Negs $negsCommit 'data/FOTUFILM_LICENSE.txt' (Join-Path $dst 'license\FOTUFILM_LICENSE.txt') 'license/FOTUFILM_LICENSE.txt'
$lines += Copy-Blob $Negs $negsCommit 'data/SPEKTRAFILM_LICENSE.txt' (Join-Path $dst 'license\SPEKTRAFILM_LICENSE.txt') 'license/SPEKTRAFILM_LICENSE.txt'
$lines += Copy-Blob $Negs $negsCommit 'data/CHANGELOG.txt' (Join-Path $dst 'license\CHANGELOG.txt') 'license/CHANGELOG.txt'
Write-Lf (Join-Path $dst 'SOURCE.txt') (@(
    "Source repository: $negsUrl"
    "Commit: $negsCommit"
    'Date: 2026-11-30'
    'Files copied unchanged (the commit''s blobs, no line-ending conversion) from data/profiles (the 54 profiles that data/spektrafilm, data/fotufilm and data/spektralab do not have), data/filters, data/presets and the licence / changelog files in data/.'
    '36 other profiles of the commit are byte-identical to data/spektrafilm (31) and data/fotufilm (5) on 2026-12-02 and are not copied.'
    "Profiles $c MUAStudio Inc. (Fotufilm, https://fotufilm.com), converted by negs; CC BY-SA 4.0 + license/FOTUFILM_LICENSE.txt (source, changes and full licence text)."
    "Datasheet profiles $c Noah Haasis (negs), after the spektrafilm method of Andrea Volpato; CC BY-SA 4.0 + license/SPEKTRAFILM_LICENSE.txt."
    "B&W expansion profiles $c spektrafilm-rs contributors; CC BY-SA 4.0."
    'filters/neutral_print_filters.json is the spektrafilm neutral-filter DB plus negs'' own pairs for the new films and papers.'
    'SHA-256 of each file:'
) + $lines)

Write-Host "copied $($stocks.Count) profiles and 6 other files from $negsCommit, blob ids match"
