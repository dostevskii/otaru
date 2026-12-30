# The build tools of an OTARU release, each from its maker's own address and checked against its SHA-256, into $env:OTARU_TOOLS, and Qt built from
# its source there. For a clean Windows PC (.github/workflows/build.yml). What is there already is left alone.
#   pwsh tools/fetch-tools.ps1
$ErrorActionPreference = 'Stop'
$ProgressPreference = 'SilentlyContinue'
$tools = $env:OTARU_TOOLS
if (-not $tools) { throw 'OTARU_TOOLS is not set' }
$tar = Join-Path $env:SystemRoot 'System32\tar.exe'   # Windows bsdtar; zip only: Windows Server 2022's has no LZMA
$down = Join-Path $tools '_downloads'
New-Item -ItemType Directory -Force $down | Out-Null

function Get-Verified([string]$url, [string]$sha256) {
    $file = Join-Path $down (Split-Path $url -Leaf)
    if (-not (Test-Path $file)) { Invoke-WebRequest $url -OutFile $file }
    $has = (Get-FileHash $file).Hash
    if ($has -ne $sha256) { Remove-Item $file; throw "SHA-256 of ${url}: $has" }
    $file
}
function Invoke-Tool([string]$exe, [string[]]$with) {
    $p = Start-Process $exe -ArgumentList $with -Wait -PassThru -NoNewWindow
    if ($p.ExitCode) { throw "$exe failed: $($p.ExitCode)" }
}

if (-not (Test-Path "$tools/mingw64")) {
    $f = Get-Verified 'https://github.com/brechtsanders/winlibs_mingw/releases/download/15.2.0posix-14.0.0-ucrt-r7/winlibs-x86_64-posix-seh-gcc-15.2.0-mingw-w64ucrt-14.0.0-r7.zip' 'cb2fbad6162540cdf5e1facdce08d4dac359e8cf64f7f696a99274291763b815'
    Invoke-Tool $tar '-xf', $f, '-C', $tools
}
if (-not (Test-Path "$tools/ninja")) {
    $f = Get-Verified 'https://github.com/ninja-build/ninja/releases/download/v1.13.2/ninja-win.zip' '07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65'
    New-Item -ItemType Directory "$tools/ninja" | Out-Null
    Invoke-Tool $tar '-xf', $f, '-C', "$tools/ninja"
}
if (-not (Test-Path "$tools/cmake")) {
    $f = Get-Verified 'https://github.com/Kitware/CMake/releases/download/v4.4.5/cmake-4.4.5-windows-x86_64.zip' '326c826486d46a23cf9d5a1c9ee3a567d427bdd02c4a34071937a2a675cff004'
    Invoke-Tool $tar '-xf', $f, '-C', $tools
    Rename-Item "$tools/cmake-4.4.5-windows-x86_64" 'cmake'
}
if (-not (Test-Path 'C:/VulkanSDK/1.4.363.1')) {   # the presets' path
    $f = Get-Verified 'https://sdk.lunarg.com/sdk/download/1.4.363.1/windows/vulkansdk-windows-X64-1.4.363.1.exe' 'c02932bd9a968b22d404536108adaacac908c081cd6b0113f5bfefc523dd0a6a'
    Invoke-Tool $f '--root', 'C:\VulkanSDK\1.4.363.1', '--accept-licenses', '--default-answer', '--confirm-command', 'install'
}
if (-not (Test-Path "$tools/innosetup7")) {
    $f = Get-Verified 'https://github.com/jrsoftware/issrc/releases/download/is-7_1_1/innosetup-7.1.1-x64.exe' '8a5a6711c3766a6e5fb74f280ba0e3551e719ce94538d901fdbd1f8f9920b3f0'
    Invoke-Tool $f '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/CURRENTUSER', "/DIR=`"$($tools.Replace('/', '\'))\innosetup7`""
}

$qt = "$tools/Qt/6.11.3-gcc15"
if (-not (Test-Path "$qt/bin/Qt6Core.dll")) {
    # only our tools and Windows on the PATH, so that nothing else of the PC gets into Qt;
    # Qt also looks in Program Files, where GitHub's runner has PostgreSQL, MySQL and OpenSSL: off by name
    $env:PATH = "$tools\mingw64\bin;$tools\ninja;$tools\cmake\bin;$env:SystemRoot\System32;$env:SystemRoot".Replace('/', '\')
    $env:VULKAN_SDK = 'C:\VulkanSDK\1.4.363.1'
    $f = Get-Verified 'https://download.qt.io/official_releases/qt/6.11/6.11.3/submodules/qtbase-everywhere-src-6.11.3.zip' '97472e0013fc687b625a22d34074ec01196038638e893ebdbb9d1e048924e543'
    New-Item -ItemType Directory -Force "$tools/Qt/src", "$tools/Qt/build" | Out-Null
    Invoke-Tool $tar '-xf', $f, '-C', "$tools/Qt/src"
    Push-Location "$tools/Qt/build"
    & "$tools/Qt/src/qtbase-everywhere-src-6.11.3/configure.bat" -prefix $qt -release -opensource -confirm-license -nomake examples -nomake tests -platform win32-g++ -feature-vulkan -no-openssl -no-sql-psql -no-sql-mysql
    if ($LASTEXITCODE) { throw 'Qt configure failed' }
    cmake --build . --parallel
    if ($LASTEXITCODE) { throw 'Qt build failed' }
    cmake --install . | Out-Null
    if ($LASTEXITCODE) { throw 'Qt install failed' }
    Pop-Location
}
