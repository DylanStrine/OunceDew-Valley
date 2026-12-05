#!/bin/sh
# SPDX-License-Identifier: MIT
# Lays out dist/switch/stardew as it goes on the SD card under /switch/: our host and launcher,
# the .NET runtime, and the game's own files copied from YOUR Stardew Valley install on this Mac
# (the Steam macOS version, 1.6). The game files only go to this local folder and from there to
# your SD card; never upload or share dist/switch/stardew.
#
#   sh tools/package-stardew.sh ["/path/to/Stardew Valley/Contents/MacOS"]
#
# Only the game's own assemblies are copied, not its .NET 6 runtime files or macOS libraries:
# the Switch 2 host brings .NET 9.0.7, SDL2, OpenAL and the rest.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
GAME="${1:-$HOME/Library/Application Support/Steam/steamapps/common/Stardew Valley/Contents/MacOS}"
OUT="$ROOT/dist/switch/stardew"
if [ ! -f "$GAME/Stardew Valley.dll" ] || [ ! -d "$GAME/../Resources/Content" ]; then
    echo "No Stardew Valley install at: $GAME" >&2
    echo "Pass the Contents/MacOS folder of your copy as the first argument." >&2
    exit 1
fi

mkdir -p "$OUT/runtime"
# Ours: replace on every run.
cp "$ROOT/host/stardew.nro" "$OUT/"
rm -f "$OUT/runtime/"*.dll
cp "$ROOT/work/runtime-9.0.7/"*.dll "$OUT/runtime/"
cp "$ROOT/managed/StardewLauncher/bin/Release/net9.0/StardewLauncher.dll" "$OUT/"

# The game's assemblies (its references that the .NET 9 runtime does not provide).
for f in "Stardew Valley.dll" StardewValley.GameData.dll MonoGame.Framework.dll xTile.dll \
         Lidgren.Network.dll BmFont.dll SkiaSharp.dll TextCopy.dll Steamworks.NET.dll GalaxyCSharp.dll \
         System.Data.HashFunction.Core.dll System.Data.HashFunction.Interfaces.dll \
         System.Data.HashFunction.xxHash.dll Microsoft.Extensions.DependencyInjection.Abstractions.dll; do
    cp "$GAME/$f" "$OUT/"
done
# SMAPI (stage 4) checks that its StardewModdingAPI.deps.json matches the game's, and otherwise
# rewrites it and exits asking to be launched again: copy both now.
cp "$GAME/Stardew Valley.deps.json" "$OUT/"
cp "$GAME/Stardew Valley.deps.json" "$OUT/StardewModdingAPI.deps.json"
# Content (about 550 MB): only changed files are copied again.
rsync -a --delete "$GAME/../Resources/Content/" "$OUT/Content/"

echo "Packaged $OUT ($(du -sh "$OUT" | cut -f1))"
echo "Copy the stardew folder to sdmc:/switch/ and launch it from kaiHEN's hbmenu."
