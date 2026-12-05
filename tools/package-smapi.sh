#!/bin/sh
# SPDX-License-Identifier: MIT
# Adds SMAPI (built from source in work/smapi by `make smapi-build`) to dist/switch/stardew, laid
# out as SMAPI's own installer does for Linux/macOS: StardewModdingAPI.dll next to the game,
# its libraries and settings in smapi-internal/, and the bundled mods in Mods/. Also adds
# SmapiSwitch.dll (Harmony support for the Switch 2) to smapi-internal/.
#
# SMAPI is open source (LGPL-3.0, https://github.com/Pathoschild/SMAPI). Mods/ is never emptied:
# your own mods stay. To start the game without SMAPI, put an empty vanilla.txt in the folder.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
SRC="$ROOT/work/smapi/src"
BIN="$SRC/SMAPI/bin/Release"
OUT="$ROOT/dist/switch/stardew"
INTERNAL="$OUT/smapi-internal"

if [ ! -f "$BIN/StardewModdingAPI.dll" ]; then
    echo "SMAPI is not built: run make smapi-build" >&2
    exit 1
fi
mkdir -p "$INTERNAL" "$OUT/Mods"

cp "$BIN/StardewModdingAPI.dll" "$OUT/"
for f in 0Harmony.dll Markdig.dll Mono.Cecil.dll Mono.Cecil.Mdb.dll Mono.Cecil.Pdb.dll MonoMod.Common.dll \
         Newtonsoft.Json.dll Pathoschild.Http.Client.dll Pintail.dll TMXTile.dll SMAPI.Toolkit.dll \
         SMAPI.Toolkit.CoreInterfaces.dll System.Net.Http.Formatting.dll; do
    cp "$BIN/$f" "$INTERNAL/"
done
rm -rf "$INTERNAL/i18n"
cp -R "$BIN/i18n" "$INTERNAL/"
cp "$BIN/SMAPI.blacklist.json" "$INTERNAL/blacklist.json"
cp "$BIN/SMAPI.config.json" "$INTERNAL/config.json"
cp "$BIN/SMAPI.metadata.json" "$INTERNAL/metadata.json"
# Our settings on top (SMAPI merges config.user.json over config.json): no update checks or
# console input (there is no network setup or keyboard console here), plain log colors, and no
# content integrity check: it MD5-hashes all of Content/ (about 550 MB) on every boot, which took
# 11.8 s on the console and slowed every boot step running beside it (about 7.5 s to the title).
cat > "$INTERNAL/config.user.json" <<'JSON'
{
    "CheckForUpdates": false,
    "CheckContentIntegrity": false,
    "DeveloperMode": false,
    "ListenForConsoleInput": false,
    "ConsoleColors": { "UseScheme": "None" }
}
JSON
cp "$ROOT/managed/SmapiSwitch/bin/Release/net9.0/SmapiSwitch.dll" "$INTERNAL/"

for mod in ConsoleCommands SaveBackup; do
    from="$SRC/SMAPI.Mods.$mod/bin/Release"
    [ -f "$from/$mod.dll" ] || from="$SRC/SMAPI.Mods.$mod/bin/Release/net6.0"
    mkdir -p "$OUT/Mods/$mod"
    cp "$from/$mod.dll" "$from/manifest.json" "$OUT/Mods/$mod/"
    [ -d "$from/i18n" ] && cp -R "$from/i18n" "$OUT/Mods/$mod/"
done

# Our own mod with Switch 2 adjustments (managed/SwitchTweaks).
mkdir -p "$OUT/Mods/SwitchTweaks"
cp "$ROOT/managed/SwitchTweaks/bin/Release/net6.0/SwitchTweaks.dll" "$ROOT/managed/SwitchTweaks/bin/Release/net6.0/manifest.json" "$OUT/Mods/SwitchTweaks/"

echo "Added SMAPI $(grep -m1 '<Version>' "$ROOT/work/smapi/build/common.targets" | sed 's/[^0-9.]//g') to $OUT"
