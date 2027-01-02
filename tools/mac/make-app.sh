#!/bin/bash
# OTARU.app, "OTARU Catalog Converter.app" and the DMG that holds both, from a finished release build on a Mac:
#   VULKAN_SDK=... QT_DIR=<Qt's prefix> bash tools/mac/make-app.sh [build folder]
# Output: <build>/dmg/OTARU-<version>-arm64.dmg and its .sha256. The programs are signed for this Mac alone (ad hoc, which Apple silicon asks for);
# without an Apple Developer signature another Mac asks before the first start.
set -euo pipefail
root="$(cd "$(dirname "$0")/../.." && pwd)"
build="${1:-$root/build/release}"; bin="$build/bin"; out="$build/dmg"; stage="$out/stage"
version="$(sed -n 's/^project(OTARU VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")"
rm -rf "$stage"; mkdir -p "$stage"

# the libraries a program or library asks for through @rpath, theirs too, into $app/Contents/Frameworks
take_libs() {
    otool -L "$1" | awk 'NR > 1 && $1 ~ /^@rpath/ {print $1}' | while read -r lib; do
        local name="${lib#@rpath/}" from to
        case "$name" in
            vulkan.framework/*) from="$VULKAN_SDK/lib/vulkan.framework/Versions/A/vulkan"; to=libvulkan.1.dylib ;;
            *) from="$QT_DIR/lib/$name"; to="$name" ;;
        esac
        [ "$(basename "$1")" = "$to" ] && continue
        chmod u+w "$1"
        install_name_tool -change "$lib" "@executable_path/../Frameworks/$to" "$1" 2>/dev/null
        [ -f "$app/Contents/Frameworks/$to" ] && continue
        cp -L "$from" "$app/Contents/Frameworks/$to"
        chmod u+w "$app/Contents/Frameworks/$to"
        if lipo -info "$from" | grep -q x86_64; then lipo "$from" -thin arm64 -output "$app/Contents/Frameworks/$to"; fi
        install_name_tool -id "@executable_path/../Frameworks/$to" "$app/Contents/Frameworks/$to" 2>/dev/null
        take_libs "$app/Contents/Frameworks/$to"
    done
}

# make_app <name> <identifier> <plugins> <programs...>: the first program is the one the app starts
make_app() {
    local name="$1" id="$2" plugins="$3"; shift 3
    app="$stage/$name.app"
    mkdir -p "$app/Contents/MacOS" "$app/Contents/Frameworks" "$app/Contents/Resources" "$app/Contents/PlugIns"
    printf '[Paths]\nPlugins = PlugIns\n' > "$app/Contents/Resources/qt.conf"
    for p in $plugins; do mkdir -p "$app/Contents/PlugIns/$(dirname "$p")"; cp "$QT_DIR/plugins/$p" "$app/Contents/PlugIns/$p"; done
    for p in "$@"; do cp "$bin/$p" "$app/Contents/MacOS/$p"; done
    find "$app/Contents/MacOS" "$app/Contents/PlugIns" -type f | while read -r f; do take_libs "$f"; done
    cp "$out/OTARU.icns" "$app/Contents/Resources/"
    cat > "$app/Contents/Info.plist" <<P
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>$name</string>
<key>CFBundleDisplayName</key><string>$name</string>
<key>CFBundleIdentifier</key><string>$id</string>
<key>CFBundleExecutable</key><string>$1</string>
<key>CFBundleIconFile</key><string>OTARU</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>CFBundleShortVersionString</key><string>$version</string>
<key>CFBundleVersion</key><string>$version</string>
<key>CFBundleDevelopmentRegion</key><string>en</string>
<key>CFBundleLocalizations</key><array><string>en</string><string>ko</string></array>
<key>LSMinimumSystemVersion</key><string>26.0</string>
<key>LSApplicationCategoryType</key><string>public.app-category.photography</string>
<key>NSHighResolutionCapable</key><true/>
<key>NSPrincipalClass</key><string>NSApplication</string>
</dict></plist>
P
}

iconset="$out/OTARU.iconset"; rm -rf "$iconset"; mkdir -p "$iconset"
for s in 16 32 128 256 512; do cp "$root/app/icons/otaru-icon-$s.png" "$iconset/icon_${s}x$s.png"; done
for s in 16 128 256; do cp "$root/app/icons/otaru-icon-$((2 * s)).png" "$iconset/icon_${s}x$s@2x.png"; done
cp "$root/app/icons/otaru-icon-64.png" "$iconset/icon_32x32@2x.png"
iconutil -c icns "$iconset" -o "$out/OTARU.icns"

make_app OTARU studio.frwks.otaru "platforms/libqcocoa.dylib" otaru otaru-mcp
res="$app/Contents/Resources"
cp -R "$root/data" "$res/data"
rm -rf "$res/data/borders/scans"   # the owner's bought film scans, a reference for drawing only: never given out
omp="$(sed -n 's/^OTARU_OMP_DIR:[A-Z]*=//p' "$build/CMakeCache.txt")"; mkdir -p "$bin/licenses/libomp"; cp "$omp/LICENSE.TXT" "$bin/licenses/libomp/"   # linked into both programs
cp -R "$bin/shaders" "$bin/fonts" "$bin/licenses" "$res/"
rm -f "$res"/shaders/*.d "$res"/shaders/*_probe.spv
cp "$root/LICENSE" "$root/NOTICE" "$res/"
mkdir -p "$res/licenses/vulkan"; cp "$root"/third_party/runtime-licenses-mac/* "$res/licenses/vulkan/"   # KosmicKrisp (Mesa) and the loader
cp "$VULKAN_SDK/lib/libvulkan_kosmickrisp.dylib" "$app/Contents/Frameworks/"   # Vulkan on Metal; the loader looks in Resources/vulkan/icd.d
mkdir -p "$res/vulkan/icd.d"
sed 's#"library_path": *"[^"]*"#"library_path": "../../../Frameworks/libvulkan_kosmickrisp.dylib"#' "$VULKAN_SDK"/share/vulkan/icd.d/*osmic*.json > "$res/vulkan/icd.d/kosmickrisp.json"
make_app "OTARU Catalog Converter" studio.frwks.otaru.convert "platforms/libqcocoa.dylib sqldrivers/libqsqlite.dylib" otaru-convert
cp -R "$bin/fonts" "$bin/licenses" "$root/LICENSE" "$root/NOTICE" "$app/Contents/Resources/"

for app in "$stage"/*.app; do
    for l in qt nlohmann-json OFL-BarlowCondensed.txt; do cp -R "$root/third_party/runtime-licenses/$l" "$app/Contents/Resources/licenses/"; done
    find "$app/Contents" -type f \( -name '*.dylib' -o -path '*/MacOS/*' \) | while read -r f; do
        chmod u+w "$f"; strip -x "$f" 2>/dev/null || true
        # nothing outside the app but the system's own
        if otool -L "$f" | awk '/^\t/ {print $1}' | grep -vE '^(/usr/lib/|/System/|@executable_path/\.\./Frameworks/)' | grep -v "^@rpath/$(basename "$f")"; then echo "$f asks for a library that is not in the app" >&2; exit 1; fi
        codesign --force --sign - "$f" 2>/dev/null
    done
    codesign --force --sign - "$app"
    codesign --verify --deep --strict "$app"
done
[ ! -e "$stage/OTARU.app/Contents/Resources/data/borders/scans" ] || { echo "the bought film scans are in the app" >&2; exit 1; }
ln -s /Applications "$stage/Applications"
dmg="$out/OTARU-$version-arm64.dmg"
for try in 1 2 3 4; do   # "Resource busy" now and then, while the system still looks at the new programs
    hdiutil create -quiet -ov -volname "OTARU $version" -srcfolder "$stage" -format ULFO "$dmg" && break
    [ $try = 4 ] && exit 1; sleep 10
done
(cd "$out" && shasum -a 256 "$(basename "$dmg")" > "$(basename "$dmg").sha256")
du -sh "$stage"/*.app "$dmg"; cat "$dmg.sha256"
