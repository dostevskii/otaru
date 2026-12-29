# Downloads third-party sources into third_party/ (git-ignored). Idempotent; verifies SHA256.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$tp   = Join-Path $root 'third_party'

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
    & (Join-Path $env:SystemRoot 'System32\tar.exe') -xzf $tgz -C $tp   # Windows bsdtar (GNU tar mis-reads C: paths)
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
        & (Join-Path $env:SystemRoot 'System32\tar.exe') -xzf $f -C $tp
        if ($LASTEXITCODE -ne 0) { throw 'tar failed' }
    }
    Write-Host "$($d.n) OK"
}

# libjxl 0.13.0 with highway, brotli and skcms (plan 22c, P22c-R5/R6): the Standard Preview store's lossless JPEG XL. The three
# go into libjxl's own third_party/<name>/ (its CMake looks there). The tar's twelve benchmark-script symlinks cannot be made
# on Windows and are left out (tools/benchmark/metrics/*-rgb.sh, *-y.sh; not built).
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'
$jxl = Join-Path $tp 'libjxl-0.13.0'
$f = Join-Path $tp '_downloads/libjxl-0.13.0.tar.gz'
Get-Verified 'https://codeload.github.com/libjxl/libjxl/tar.gz/refs/tags/v0.13.0' $f `
    '24D18C9AF2D1F5A17730B3F8D3F70A5C16E5AC303F5D9D5FE9DC00CF7CA82AF2'
if (-not (Test-Path (Join-Path $jxl 'CMakeLists.txt'))) {
    & $tar -xzf $f -C $tp --exclude 'libjxl-0.13.0/tools/benchmark/metrics/*-rgb.sh' --exclude 'libjxl-0.13.0/tools/benchmark/metrics/*-y.sh'
    if ($LASTEXITCODE -ne 0) { throw 'tar failed' }
}
$subs = @(
    @{ n = 'highway'; f = 'highway-457c891.tar.gz';
       u = 'https://codeload.github.com/google/highway/tar.gz/457c891775a7397bdb0376bb1031e6e027af1c48';
       h = '5124B0501C98D9930DBB065BFA1A5BBBD59CE0F12FACB7E1E33AAEF01A5F1F1A'; k = 'CMakeLists.txt' },
    @{ n = 'brotli'; f = 'brotli-db24a98.tar.gz';
       u = 'https://codeload.github.com/google/brotli/tar.gz/db24a98aed38a16de78cc05ca15cdd8dc2a0d92d';
       h = '113B9685DFC14DD2F3360D077283266EEC2FBDFB0FE3E5600F11BE151DA0D68E'; k = 'c/include/brotli/decode.h' },
    @{ n = 'skcms'; f = 'skcms-96d9171.tar.gz';
       u = 'https://codeload.github.com/google/skcms/tar.gz/96d9171c94b937a1b5f0293de7309ac16311b722';
       h = '9BB4B5BBA0B7C04F6C2BCE9FF713D61E23C9A20C4945161AE16290498AD74627'; k = 'skcms.h' }
)
foreach ($d in $subs) {
    $f = Join-Path $tp "_downloads/$($d.f)"
    Get-Verified $d.u $f $d.h
    $dest = Join-Path $jxl "third_party/$($d.n)"
    if (-not (Test-Path (Join-Path $dest $d.k))) {
        New-Item -ItemType Directory -Force $dest | Out-Null
        & $tar -xzf $f -C $dest --strip-components 1
        if ($LASTEXITCODE -ne 0) { throw 'tar failed' }
    }
    Write-Host "$($d.n) OK"
}
Write-Host 'libjxl-0.13.0 OK'
