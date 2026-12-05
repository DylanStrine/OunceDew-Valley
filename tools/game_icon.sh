#!/bin/sh
# SPDX-License-Identifier: MIT
# Makes the hbmenu icon (host/icons/stardew-game.jpg, 256x256) at build time from your own
# Stardew Valley install: the title-screen "STARDEW VALLEY" sign (Content/LooseSprites/logo.xnb)
# fitted to the width over a blue gradient; if that can't be made, the Mac app icon
# (Contents/Resources/App.icns). It's the game's art, so it's only ever made on your Mac and is in
# .gitignore. Without an install the build uses host/icons/stardew.jpg if you made one, else
# libnx's default icon. Needs Python 3 with Pillow for the sign (and a C compiler, which macOS's
# command line tools have).
#   sh tools/game_icon.sh ["/path/to/Stardew Valley/Contents/MacOS"]
set -eu
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
GAME="${1:-$HOME/Library/Application Support/Steam/steamapps/common/Stardew Valley/Contents/MacOS}"
LOGO="$GAME/../Resources/Content/LooseSprites/logo.xnb"
ICNS="$GAME/../Resources/App.icns"
OUT="$ROOT/host/icons/stardew-game.jpg"
if [ ! -f "$LOGO" ] && [ ! -f "$ICNS" ]; then
    echo "game_icon: no Stardew Valley install at $GAME; using your own icon or the default" >&2
    rm -f "$OUT"
    exit 0
fi
# already made from these files by this script
if [ -f "$OUT" ] && [ "$OUT" -nt "$0" ] && { [ ! -f "$LOGO" ] || [ "$OUT" -nt "$LOGO" ]; } && { [ ! -f "$ICNS" ] || [ "$OUT" -nt "$ICNS" ]; }; then
    exit 0
fi
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
mkdir -p "$ROOT/host/icons"
HAVE_PIL=0
python3 -c "import PIL" 2>/dev/null && HAVE_PIL=1

# 1. the sign
if [ -f "$LOGO" ] && [ $HAVE_PIL = 1 ] && cc -O2 -o "$TMP/xnb2rgba" "$ROOT/tools/xnb2rgba.c" "$ROOT/host/source-mg/xnb.c" -I"$ROOT/host/source-mg" 2>"$TMP/cc.log"; then
    if SIZE="$("$TMP/xnb2rgba" "$LOGO" "$TMP/logo.rgba")"; then
        python3 - "$TMP/logo.rgba" $SIZE "$OUT" <<'PY'
import sys
from PIL import Image
path, w, h, out = sys.argv[1], int(sys.argv[2]), int(sys.argv[3]), sys.argv[4]
S = 256
logo = Image.frombytes("RGBa", (w, h), open(path, "rb").read())  # premultiplied, as the game stores it
# fit to the width: hard pixel edges if enlarged, smooth if made smaller
nw = S - 8
nh = round(h * nw / w)
logo = logo.resize((nw, nh), Image.NEAREST if nw >= w else Image.LANCZOS).convert("RGBA")
a, b = (0x00, 0xa2, 0xff), (0x2b, 0x42, 0x88)  # the loading screen's gradient
bg = Image.new("RGBA", (S, S))
bg.putdata([tuple(round(a[k] + (b[k] - a[k]) * (x + y) / (2 * S - 2)) for k in range(3)) + (255,) for y in range(S) for x in range(S)])
bg.alpha_composite(logo, ((S - nw) // 2, (S - nh) // 2))
bg.convert("RGB").save(out, quality=95)
PY
        echo "game_icon: made $OUT from your install's logo.xnb"
        exit 0
    fi
fi
[ -f "$LOGO" ] && echo "game_icon: couldn't make the icon from logo.xnb (needs Pillow and cc); trying App.icns" >&2

# 2. the Mac app icon (small pixel art: enlarged with hard edges)
if [ -f "$ICNS" ]; then
    iconutil -c iconset -o "$TMP/App.iconset" "$ICNS"
    BIG="$(ls -S "$TMP/App.iconset"/*.png | head -n 1)"
    if [ $HAVE_PIL = 1 ]; then
        python3 - "$BIG" "$OUT" <<'PY'
import sys
from PIL import Image
S = 256
im = Image.open(sys.argv[1]).convert("RGBA").resize((S, S), Image.NEAREST)
a, b = (0x00, 0xa2, 0xff), (0x2b, 0x42, 0x88)
bg = Image.new("RGBA", (S, S))
bg.putdata([tuple(round(a[k] + (b[k] - a[k]) * (x + y) / (2 * S - 2)) for k in range(3)) + (255,) for y in range(S) for x in range(S)])
bg.alpha_composite(im)
bg.convert("RGB").save(sys.argv[2], quality=95)
PY
    else
        sips -s format jpeg -z 256 256 "$BIG" --out "$OUT" >/dev/null
    fi
    echo "game_icon: made $OUT from your install's App.icns"
    exit 0
fi
rm -f "$OUT"
