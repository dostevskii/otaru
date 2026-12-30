# OTARU-<version>-setup.exe from a finished release build: only the files the program needs, by name, then Inno Setup.
#   pwsh tools/make-installer.ps1 [-Iscc <ISCC.exe>] [-Strip <strip.exe>]
# Output: build/release/installer/OTARU-<version>-setup.exe and its .sha256
param([string]$Iscc = "$env:USERPROFILE\devtools\innosetup7\ISCC.exe", [string]$Strip = "$env:USERPROFILE\devtools\mingw64\bin\strip.exe")
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$bin = Join-Path $root 'build\release\bin'
$out = Join-Path $root 'build\release\installer'
$stage = Join-Path $out 'stage'

$version = [regex]::Match((Get-Content (Join-Path $root 'CMakeLists.txt') -Raw), 'project\(OTARU VERSION ([\d.]+)').Groups[1].Value
if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
New-Item -ItemType Directory -Force $stage | Out-Null

function Add-File([string]$from, [string]$to) {   # a missing file stops the script
    $target = Join-Path $stage $to
    New-Item -ItemType Directory -Force (Split-Path $target) | Out-Null
    Copy-Item -LiteralPath $from $target
}
foreach ($exe in 'otaru.exe', 'otaru-convert.exe', 'otaru-mcp.exe') {
    $has = (Get-Item (Join-Path $bin $exe)).VersionInfo.ProductVersion
    if ($has -ne $version) { throw "$exe says version $has, CMakeLists.txt $version (app/version.rci)" }
    Add-File (Join-Path $bin $exe) $exe
}
foreach ($dll in 'Qt6Core', 'Qt6Gui', 'Qt6Widgets', 'Qt6Network', 'Qt6Sql', 'libstdc++-6', 'libgcc_s_seh-1', 'libwinpthread-1', 'libgomp-1', 'libdl') {
    Add-File (Join-Path $bin "$dll.dll") "$dll.dll"
}
Add-File (Join-Path $bin 'platforms\qwindows.dll') 'platforms\qwindows.dll'
Add-File (Join-Path $bin 'sqldrivers\qsqlite.dll') 'sqldrivers\qsqlite.dll'
foreach ($dir in 'fonts', 'licenses', 'shaders') { Copy-Item (Join-Path $bin $dir) $stage -Recurse }
Remove-Item (Join-Path $stage 'shaders\*.d')   # the shader compiler's dependency lists: the build PC's paths, of no use to the program
Remove-Item (Join-Path $stage 'shaders\*_probe.spv')   # the tests'
Copy-Item (Join-Path $root 'data') $stage -Recurse   # the source's, not bin's: a file deleted from the source stays in bin
$scans = Join-Path $stage 'data\borders\scans'   # the owner's bought film scans, a reference for drawing only: never given out
if (Test-Path $scans) { Remove-Item $scans -Recurse -Force }
if (Test-Path $scans) { throw 'the bought film scans are in the stage' }
Copy-Item (Join-Path $root 'third_party\runtime-licenses\*') (Join-Path $stage 'licenses') -Recurse
foreach ($text in 'LICENSE', 'NOTICE') { Add-File (Join-Path $root $text) $text }

# The debug information (about 25 MB, of no use to the program) goes from the stage's copies; bin keeps it for finding a fault.
foreach ($file in Get-ChildItem $stage -Recurse -Include *.exe, *.dll) {
    & $Strip -s $file.FullName
    if ($LASTEXITCODE) { throw "strip failed: $($file.Name)" }
}
# Every DLL that a staged file asks for is in the stage or Windows' own; vulkan-1.dll comes with the graphics driver.
$files = Get-ChildItem $stage -Recurse -Include *.exe, *.dll
foreach ($file in $files) {
    foreach ($m in & (Join-Path (Split-Path $Strip) 'objdump.exe') -p $file.FullName | Select-String 'DLL Name: (\S+)') {
        $dll = $m.Matches[0].Groups[1].Value
        if ($files.Name -notcontains $dll -and $dll -notlike 'api-ms-win-*' -and $dll -ne 'vulkan-1.dll' -and
            -not (Test-Path "$env:SystemRoot\System32\$dll")) { throw "$($file.Name) needs $dll, which is not in the stage" }
    }
}

& $Iscc /Qp "/DStage=$stage" "/DOutput=$out" "/DVersion=$version" (Join-Path $root 'installer\otaru.iss')
if ($LASTEXITCODE) { throw "ISCC failed: $LASTEXITCODE" }
$setup = Join-Path $out "OTARU-$version-setup.exe"
$hash = (Get-FileHash $setup).Hash.ToLower()
"$hash  $(Split-Path $setup -Leaf)" | Set-Content "$setup.sha256" -Encoding ascii
'{0}: {1:N1} MB, installed {2:N1} MB, {3} files, sha256 {4}' -f $setup, ((Get-Item $setup).Length / 1MB),
    ((Get-ChildItem $stage -Recurse -File | Measure-Object Length -Sum).Sum / 1MB), (Get-ChildItem $stage -Recurse -File).Count, $hash
