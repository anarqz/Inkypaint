#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the inkypaint contributors
#
# Builds the inkypaint launcher (src/launcher, SwiftUI, macOS 26 and later) into a self-contained app:
#
#   build/launcher/inkypaint.app/Contents/
#     MacOS/Inkypaint        the launcher
#     MacOS/scarletnx        the runtime: extracts, recompiles and, copied next to the game, runs it
#     Frameworks/            MoltenVK, KosmicKrisp with its Vulkan loader and ICD JSON (when a LunarG Vulkan SDK is
#                            installed), and Homebrew's LLVM with what it links, all found through @rpath
#     Resources/             the icon, the ink splats and the catalogs of the languages (i18n/)
#
# The runtime must be built first (./inkypaint.sh build, which `./inkypaint.sh launcher` runs). Nothing of the game
# goes in the app. Needs Xcode 26 (Liquid Glass is in the macOS 26 SDK). The app is signed ad hoc, for this Mac.
#
# Tunables: INKY_RUNTIME (default build/macos/scarletnx), INKY_APP_OUT (default build/launcher), INKY_VERSION,
# INKY_KOSMICKRISP (a LunarG Vulkan SDK's macOS folder whose KosmicKrisp the app carries; default local/kosmickrisp,
# else the newest one under ~/VulkanSDK that has it; none to leave it out). local/kosmickrisp holds only what the app
# takes from an SDK: lib/libvulkan_kosmickrisp.dylib, lib/libvulkan.1.dylib, share/vulkan/icd.d/'s KosmicKrisp JSON and
# the licenses (src/launcher/README.md), so the SDK can be uninstalled once they are copied.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
LAUNCHER="$ROOT/src/launcher"
OUT="${INKY_APP_OUT:-$ROOT/build/launcher}"
APP="$OUT/inkypaint.app"
RUNTIME="${INKY_RUNTIME:-$ROOT/build/macos/scarletnx}"
VERSION="${INKY_VERSION:-0.1.0}"

say() { printf '\033[1;35m[launcher]\033[0m %s\n' "$*"; }
die() { printf '\033[1;31m[launcher]\033[0m %s\n' "$*" >&2; exit 1; }

[ "$(uname -s)" = Darwin ] || die "the launcher is a macOS app: build it on the Mac"
xcrun --find swift > /dev/null 2>&1 || die "no Swift toolchain: install Xcode 26 and run xcode-select -s /Applications/Xcode.app"
[ -x "$RUNTIME" ] || die "no runtime at $RUNTIME: ./inkypaint.sh build"
MVK="$(find "$ROOT/local/moltenvk" -path '*/dynamic/*' -name libMoltenVK.dylib 2>/dev/null | head -1 || true)" # no folder: the check below says so (pipefail would end the script silently)
[ -n "$MVK" ] || die "no MoltenVK in local/moltenvk: ./inkypaint.sh setup"

# ---------------------------------------------------------------------------------------------------- the launcher
say "building the launcher (Swift, release)"
xcrun swift build -c release --arch arm64 --package-path "$LAUNCHER"
BIN="$(xcrun swift build -c release --arch arm64 --package-path "$LAUNCHER" --show-bin-path)"

rm -rf "$APP"
C="$APP/Contents"
mkdir -p "$C/MacOS" "$C/Resources" "$C/Frameworks"
cp "$BIN/Inkypaint" "$C/MacOS/Inkypaint"
# the ink splats, where Bundle.main finds them (dist/launcher: the repository keeps its binaries in dist/)
cp "$ROOT"/dist/launcher/splat-*.png "$C/Resources/"
# the launcher's catalogs (tools/launcher_i18n.py), where Localizer.swift finds them. There can be none yet
mkdir -p "$C/Resources/i18n"
for f in "$ROOT"/dist/launcher/i18n/*.json; do
    if [ -f "$f" ]; then cp "$f" "$C/Resources/i18n/"; fi
done
# the game's logo, when you have put it in local/branding (it is the game's: it stays out of git)
if ls "$ROOT"/local/branding/*.png > /dev/null 2>&1; then
    cp "$ROOT"/local/branding/*.png "$C/Resources/"
else
    say "no local/branding/splatoon3-logo.png: the Play page shows the title in type"
fi

build_number="$(git -C "$ROOT" rev-list --count HEAD 2>/dev/null || echo 1)"
sed -e "s/@VERSION@/$VERSION/" -e "s/@BUILD@/$build_number/" "$LAUNCHER/Packaging/Info.plist" > "$C/Info.plist"
printf 'APPL????' > "$C/PkgInfo"

say "making the icon"
iconset="$(mktemp -d)/AppIcon.iconset"
mkdir -p "$iconset"
for s in 16 32 128 256 512; do
    sips -z $s $s "$ROOT/dist/launcher/AppIcon-1024.png" --out "$iconset/icon_${s}x${s}.png" > /dev/null
    sips -z $((s * 2)) $((s * 2)) "$ROOT/dist/launcher/AppIcon-1024.png" --out "$iconset/icon_${s}x${s}@2x.png" > /dev/null
done
iconutil -c icns "$iconset" -o "$C/Resources/AppIcon.icns"

# ---------------------------------------------------------------------------------------------------- the runtime
say "bundling the runtime, MoltenVK and LLVM"
cp -L "$RUNTIME" "$C/MacOS/scarletnx"
chmod u+w,+x "$C/MacOS/scarletnx"
cp -L "$MVK" "$C/Frameworks/libMoltenVK.dylib"
chmod u+w "$C/Frameworks/libMoltenVK.dylib"

FW="$C/Frameworks"

# KosmicKrisp, as cmake/apple_package.cmake carries it (docs/hosts/apple.md): the driver, the Vulkan loader and an ICD
# JSON whose library path is relative, side by side in Frameworks, where the runtime looks (snx_vulkan_kosmickrisp_icd)
# and from where it deploys the three beside a game's runtime copy. LunarG's SDK build is self-contained. Homebrew's
# mesa links the prefix's libraries and can need a newer macOS, so it is not carried
kk_sdk() { # local/kosmickrisp (the SDK's few files kept, the SDK itself gone), else the newest ~/VulkanSDK/<version>/macOS
    local d
    for d in "$ROOT/local/kosmickrisp" $(ls -d "$HOME"/VulkanSDK/*/macOS 2> /dev/null | sort -rV); do
        [ -f "$d/lib/libvulkan_kosmickrisp.dylib" ] && { echo "$d"; return 0; }
    done
    return 1
}
KK="${INKY_KOSMICKRISP-}"
[ -n "$KK" ] || KK="$(kk_sdk || true)"
if [ "$KK" = none ] || [ -z "$KK" ]; then
    say "no KosmicKrisp (a LunarG Vulkan SDK in ~/VulkanSDK, or INKY_KOSMICKRISP): Vulkan runs on MoltenVK alone"
else
    kk_driver="$KK/lib/libvulkan_kosmickrisp.dylib"
    kk_loader="$KK/lib/libvulkan.1.dylib"
    [ -f "$kk_loader" ] || kk_loader="$(ls "$KK"/lib/libvulkan.1.*.dylib 2> /dev/null | head -1 || true)"
    [ -f "$kk_driver" ] || die "INKY_KOSMICKRISP=$KK has no lib/libvulkan_kosmickrisp.dylib"
    [ -n "$kk_loader" ] && [ -f "$kk_loader" ] || die "INKY_KOSMICKRISP=$KK has no Vulkan loader (lib/libvulkan.1.dylib)"
    # the API version the SDK's own ICD JSON gives the driver
    kk_api="$(cat "$KK"/share/vulkan/icd.d/*[Kk]osmic[Kk]risp*.json 2> /dev/null |
              sed -n 's/.*"api_version"[[:space:]]*:[[:space:]]*"\([0-9.]*\)".*/\1/p' | head -1 || true)"
    [ -n "$kk_api" ] || kk_api=1.3.0
    cp -L "$kk_driver" "$FW/libvulkan_kosmickrisp.dylib"
    cp -L "$kk_loader" "$FW/libvulkan.1.dylib"
    chmod u+w "$FW/libvulkan_kosmickrisp.dylib" "$FW/libvulkan.1.dylib"
    install_name_tool -id "@rpath/libvulkan_kosmickrisp.dylib" "$FW/libvulkan_kosmickrisp.dylib" 2> /dev/null || true
    install_name_tool -id "@rpath/libvulkan.1.dylib" "$FW/libvulkan.1.dylib" 2> /dev/null || true
    printf '{\n    "file_format_version": "1.0.0",\n    "ICD": {\n        "library_path": "libvulkan_kosmickrisp.dylib",\n        "api_version": "%s"\n    }\n}\n' \
        "$kk_api" > "$FW/libkosmickrisp_icd.json"
    # their licenses (Mesa's MIT, the loader's Apache 2.0), with the SDK's own collection when it has one
    mkdir -p "$C/Resources/licenses/KosmicKrisp"
    for l in "$KK/Licenses" "$KK/../Licenses"; do
        if [ -d "$l" ]; then cp -R "$l/." "$C/Resources/licenses/KosmicKrisp/"; fi
    done
    for f in "$KK"/LICENSE* "$KK"/../LICENSE*; do
        if [ -f "$f" ]; then cp "$f" "$C/Resources/licenses/KosmicKrisp/"; fi
    done
    say "KosmicKrisp from $KK (API $kk_api)"
fi

is_system() { case "$1" in /usr/lib/*|/System/*) return 0 ;; *) return 1 ;; esac; }
rpaths_of() { otool -l "$1" | awk '/cmd LC_RPATH/{r=1} r && /path /{print $2; r=0}'; }

# A dependency's install name made a file: absolute, or through @rpath/@loader_path and the original's rpaths
resolve() { # dep, original file
    local dep="$1" orig="$2" name d
    case "$dep" in
        @rpath/*|@loader_path/*|@executable_path/*)
            name="${dep#*/}"
            for d in $(rpaths_of "$orig" | sed "s|@loader_path|$(dirname "$orig")|") "$(dirname "$orig")" \
                     /opt/homebrew/lib /opt/homebrew/opt/llvm/lib; do
                [ -f "$d/$name" ] && { echo "$d/$name"; return 0; }
            done
            return 1 ;;
        *) [ -f "$dep" ] && echo "$dep" ;;
    esac
}

# The non-system libraries file links, copied into Frameworks (with theirs, recursively) and linked through @rpath.
# orig is where file came from, for its @rpath dependencies
bundle_deps() { # file, original file
    local file="$1" orig="$2" own dep path name
    own="$(otool -D "$file" 2>/dev/null | sed -n 2p)"
    for dep in $(otool -L "$file" | tail -n +2 | awk '{print $1}'); do
        [ "$dep" = "$own" ] && continue
        is_system "$dep" && continue
        name="$(basename "$dep")"
        [ "$dep" = "@rpath/$name" ] && [ -f "$FW/$name" ] && continue
        path="$(resolve "$dep" "$orig")" || die "can't find $dep (linked by $(basename "$file"))"
        if [ ! -f "$FW/$name" ]; then
            cp -L "$path" "$FW/$name"
            chmod u+w "$FW/$name"
            install_name_tool -id "@rpath/$name" "$FW/$name" 2> /dev/null
            bundle_deps "$FW/$name" "$path"
        fi
        install_name_tool -change "$dep" "@rpath/$name" "$file" 2> /dev/null
    done
    for r in $(rpaths_of "$file"); do install_name_tool -delete_rpath "$r" "$file" 2> /dev/null || true; done
}

bundle_deps "$C/MacOS/scarletnx" "$RUNTIME"
# the KosmicKrisp driver and loader link the system alone: this stops the build if a copy needs anything else
for kk in libvulkan_kosmickrisp.dylib libvulkan.1.dylib; do
    if [ -f "$FW/$kk" ]; then bundle_deps "$FW/$kk" "$FW/$kk"; fi
done
install_name_tool -add_rpath "@executable_path/../Frameworks" "$C/MacOS/scarletnx"
for lib in "$FW"/*.dylib; do
    install_name_tool -add_rpath "@loader_path" "$lib" 2> /dev/null || true
done

# ---------------------------------------------------------------------------------------------------- signing
say "signing (ad hoc)"
for lib in "$FW"/*.dylib; do codesign --force --sign - --timestamp=none "$lib"; done
codesign --force --sign - --timestamp=none "$C/MacOS/scarletnx"
codesign --force --sign - --timestamp=none "$C/MacOS/Inkypaint"
codesign --force --sign - --timestamp=none "$APP"

# the runtime loads from the app alone (no Homebrew path left), or this says what it looked for
if otool -L "$C/MacOS/scarletnx" | grep -q /opt/homebrew; then die "the runtime still links Homebrew: $(otool -L "$C/MacOS/scarletnx" | grep /opt/homebrew)"; fi
if "$C/MacOS/scarletnx" --help 2>&1 | grep -q "Library not loaded"; then
    "$C/MacOS/scarletnx" --help 2>&1 | grep -A3 "Library not loaded" >&2
    die "the bundled runtime can't load its libraries"
fi

say "done: $APP ($(du -sh "$APP" | cut -f1))"
say "frameworks: $(ls "$FW" | tr '\n' ' ')"
