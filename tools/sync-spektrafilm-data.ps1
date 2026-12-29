param([string]$OracleDir = "$env:USERPROFILE\devtools\spektrafilm-oracle-28bf883")
$ErrorActionPreference = 'Stop'

$repoUrl = 'https://github.com/andreavolpato/spektrafilm.git'
$commit  = '28bf883e1672e884307edc75852549376e13644e'
$dataRel = 'src/spektrafilm/data'
# Left out of the copy and of the blob check (P10-R11): the reflectance LUTs OTARU does not use. Paths relative to
# $dataRel, '/' separators.
$excluded = @('^luts/spectral_upsampling/[^/]+_reflectance_xy_tc\.(npy|toml)$')
function Test-Excluded([string]$rel) { foreach ($re in $excluded) { if ($rel -match $re) { return $true } }; return $false }

# No line-ending conversion: the copy must be byte-identical to the pinned blobs.
if (-not (Test-Path $OracleDir)) {
    git clone -c core.autocrlf=false $repoUrl $OracleDir
    if ($LASTEXITCODE -ne 0) { throw 'git clone failed' }
}
git -C $OracleDir config core.autocrlf false
git -C $OracleDir checkout --detach $commit
if ($LASTEXITCODE -ne 0) { throw 'git checkout failed' }
$head = (git -C $OracleDir rev-parse HEAD).Trim()
if ($head -ne $commit) { throw "HEAD is $head, expected $commit" }
# Re-materialize the working tree so an older autocrlf checkout becomes LF.
git -C $OracleDir rm -q -r --cached .
git -C $OracleDir reset -q --hard
if ($LASTEXITCODE -ne 0) { throw 'git reset failed' }

$src = Join-Path $OracleDir $dataRel.Replace('/', '\')
$dst = Join-Path (Split-Path $PSScriptRoot -Parent) 'data\spektrafilm'
if (Test-Path $dst) { Remove-Item $dst -Recurse -Force }
New-Item -ItemType Directory -Path $dst | Out-Null

$srcFull = (Resolve-Path $src).Path.TrimEnd('\')
$files = Get-ChildItem $srcFull -Recurse -File |
    Where-Object { $_.Extension -ne '.py' -and $_.FullName -notmatch '[\\/]__pycache__[\\/]' }
foreach ($f in $files) {
    $rel = $f.FullName.Substring($srcFull.Length + 1)
    if (Test-Excluded $rel.Replace('\', '/')) { continue }
    $target = Join-Path $dst $rel
    New-Item -ItemType Directory -Path (Split-Path $target -Parent) -Force | Out-Null
    Copy-Item $f.FullName $target
}

# Verify against the pinned commit's blobs, not the working tree.
$expected = @{}
git -C $OracleDir -c core.quotepath=false ls-tree -r $commit -- $dataRel | ForEach-Object {
    $meta, $path = $_ -split "`t", 2
    $rel = $path.Substring($dataRel.Length + 1)
    if ($rel -notmatch '\.py$' -and $rel -notmatch '(^|/)__pycache__/' -and -not (Test-Excluded $rel)) {
        $expected[$rel] = ($meta -split ' ')[2]
    }
}
$actual = @{}
foreach ($f in Get-ChildItem $dst -Recurse -File) {
    $rel = $f.FullName.Substring($dst.Length + 1).Replace('\', '/')
    $actual[$rel] = (git hash-object --no-filters $f.FullName).Trim()
}
foreach ($rel in $expected.Keys) {
    if (-not $actual.ContainsKey($rel)) { throw "missing: $rel" }
    if ($actual[$rel] -ne $expected[$rel]) { throw "blob mismatch: $rel" }
}
if ($actual.Count -ne $expected.Count) { throw "file set differs: copied $($actual.Count), pinned $($expected.Count)" }

$text = @(
    "Source repository: $repoUrl"
    "Commit: $commit"
    'Date: 2026-07-08'
    "Files copied unchanged from $dataRel (excluding *.py and __pycache__)."
    "Excluded: $($excluded -join ', ') (P10-R11: reflectance LUTs not used by OTARU). BW profile set included (M7d1)."
    "Profiles and LUTs $([char]0xA9) Andrea Volpato, CC BY-SA 4.0 + license/SPEKTRAFILM_LICENSE.txt"   # (c) as a code point: Windows PowerShell reads this file in the ANSI code page
    'The presets TOMLs (presets/*.toml), the Hoya CSVs (filters/colored/hoya/*.csv) and the filter database (filters/neutral_print_filters.json) fall under the upstream repository''s GPL-3.0 (its LICENSE).'
) -join "`n"
[System.IO.File]::WriteAllText((Join-Path $dst 'SOURCE.txt'), $text + "`n", [System.Text.UTF8Encoding]::new($false))

Write-Host "copied $($expected.Count) files, all blob ids match pinned commit"
