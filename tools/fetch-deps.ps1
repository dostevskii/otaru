# Downloads third-party sources into third_party/ (git-ignored). Idempotent; verifies SHA256.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$tp   = Join-Path $root 'third_party'
$tar  = if ($IsMacOS) { '/usr/bin/tar' } else { Join-Path $env:SystemRoot 'System32\tar.exe' }   # Windows bsdtar (GNU tar mis-reads C: paths)

function Get-Verified($url, $dest, $sha256) {
    New-Item -ItemType Directory -Force (Split-Path $dest) | Out-Null
    if (-not (Test-Path $dest) -or (Get-FileHash $dest -Algorithm SHA256).Hash -ne $sha256) {
        Invoke-WebRequest -Uri $url -OutFile $dest
    }
    $h = (Get-FileHash $dest -Algorithm SHA256).Hash
    if ($h -ne $sha256) { Remove-Item $dest; throw "SHA256 mismatch for ${url}: $h" }
}

Get-Verified 'https://github.com/nlohmann/json/releases/download/v3.12.0/json.hpp' `
    (Join-Path $tp 'nlohmann/json.hpp') 'AAF127C04CB31C406E5B04A63F1AE89369FCCDE6D8FA7CDDA1ED4F32DFC5DE63'
Write-Host 'json.hpp OK'

$libraw = 'a8f6488f4403ea3bd8d7ec6b16e904b2e82b89b3'   # LibRaw's development version of 2026-12-24
$tgz = Join-Path $tp "_downloads/LibRaw-$libraw.tar.gz"
Get-Verified "https://codeload.github.com/LibRaw/LibRaw/tar.gz/$libraw" $tgz `
    '7E01918F571D3A8275015825EEB01FA6C6DB4B948475F165D6E8DE35ACE60C85'
if (-not (Test-Path (Join-Path $tp 'LibRaw-a8f6488f'))) {
    & $tar -xzf $tgz -C $tp
    if ($LASTEXITCODE -ne 0) { throw 'tar failed' }
    Rename-Item (Join-Path $tp "LibRaw-$libraw") 'LibRaw-a8f6488f'
}
Write-Host 'LibRaw-a8f6488f OK'

# zlib and libjpeg-turbo for LibRaw (plan 17 task 1, P17-R11): deflate and lossy-JPEG DNGs. SHA256 from the GitHub release pages.
$deps = @(
    @{ n = 'zlib-1.4'; u = 'https://github.com/madler/zlib/releases/download/v1.4/zlib-1.4.tar.gz';
       h = '02DD159783677A749C04ADBDD02B55B8A2BCC7E054F51B76B549199A916AD584' },
    @{ n = 'libjpeg-turbo-3.2.2'; u = 'https://github.com/libjpeg-turbo/libjpeg-turbo/releases/download/3.2.2/libjpeg-turbo-3.2.2.tar.gz';
       h = '6D47C2B56790451C118A7A5D6A905C7A0F0CA51BA7ADEAF5321F576D95ED385A' }
)
foreach ($d in $deps) {
    $f = Join-Path $tp "_downloads/$($d.n).tar.gz"
    Get-Verified $d.u $f $d.h
    if (-not (Test-Path (Join-Path $tp $d.n))) {
        & $tar -xzf $f -C $tp
        if ($LASTEXITCODE -ne 0) { throw 'tar failed' }
    }
    Write-Host "$($d.n) OK"
}
