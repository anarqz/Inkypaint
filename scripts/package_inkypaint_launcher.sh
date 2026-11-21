#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

if [[ $# -lt 2 || $# -gt 3 ]]; then
    echo "Usage: $0 /path/to/Python /path/to/Inkypaint.app [/path/to/Game.app]" >&2
    exit 2
fi
root="$(cd "$(dirname "$0")/.." && pwd -P)"
python="$1"
app="$2"
game=${3:-}
if [[ "$python" != /* || ! -x "$python" || "$app" != /* || "$app" != *.app || ( -n "$game" && "$game" != /* ) ]]; then
    echo "Use absolute paths, an executable Python, and an .app destination." >&2
    exit 2
fi
if [[ -e "$app" || -L "$app" ]]; then
    echo "The destination app already exists." >&2
    exit 2
fi
mkdir -p "$(dirname "$app")"
stage="$(mktemp -d "$(dirname "$app")/.inkypaint-launcher.XXXXXX")"
trap 'rm -rf "$stage"' EXIT
scratch="${INKYPAINT_LAUNCHER_SCRATCH:-$root/src/launcher/.build}"
swift build --package-path "$root/src/launcher" --scratch-path "$scratch" -c release
bin="$(swift build --package-path "$root/src/launcher" --scratch-path "$scratch" -c release --show-bin-path)"
bundle="$stage/Inkypaint.app"
mkdir -p "$bundle/Contents/MacOS" "$bundle/Contents/Resources"
cp "$bin/Inkypaint" "$bundle/Contents/MacOS/Inkypaint"
cp "$root"/dist/launcher/splat-*.png "$bundle/Contents/Resources/"
icons="$stage/AppIcon.iconset"
mkdir "$icons"
for size in 16 32 128 256 512; do
    sips -z "$size" "$size" "$root/dist/launcher/AppIcon-1024.png" --out "$icons/icon_${size}x${size}.png" >/dev/null
    doubled=$((size * 2))
    sips -z "$doubled" "$doubled" "$root/dist/launcher/AppIcon-1024.png" --out "$icons/icon_${size}x${size}@2x.png" >/dev/null
done
iconutil -c icns "$icons" -o "$bundle/Contents/Resources/AppIcon.icns"
"$python" - "$root" "$bundle" "$python" "$game" <<'PY'
import plistlib, sys
from pathlib import Path
root, bundle, python, game = sys.argv[1:]
info = plistlib.loads((Path(root) / 'src/launcher/Packaging/Info.plist').read_bytes())
info.update(CFBundleIdentifier='net.grid0.inkypaint.nxnative.launcher',
            CFBundleDisplayName='Inkypaint nxnative', CFBundleName='Inkypaint nxnative',
            CFBundleVersion='1', CFBundleShortVersionString='0.3.0',
            InkypaintNxnativeRoot=root, InkypaintNxnativePython=python)
if game:
    info['InkypaintNxnativeGame'] = game
(Path(bundle) / 'Contents/Info.plist').write_bytes(plistlib.dumps(info))
PY
codesign --force --sign - "$bundle"
codesign --verify --strict "$bundle"
mv "$bundle" "$app"
printf '%s\n' "$app"
