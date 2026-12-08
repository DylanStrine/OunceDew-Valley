#!/bin/sh
# SPDX-License-Identifier: MIT
# Makes the zip for a GitHub release: everything that goes in /switch/stardew except the game's own files,
# which each player copies from their own install (see INSTALL.txt in the zip).
#
#   sh tools/package-release.sh VERSION [WORK_FOLDER] [GAME_FOLDER]
#
# WORK_FOLDER is the "work" folder of a finished build and GAME_FOLDER its dist/switch/stardew, which our mod is
# compiled against. Only files tracked by git are compiled, in a temporary copy: your own icon and loading
# picture, which may be game art, stay out, and so do the paths on this computer. At the end the zip's files
# are checked against GAME_FOLDER; if any is one of the game's, there is no zip.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION="${1:?usage: package-release.sh VERSION [WORK_FOLDER] [GAME_FOLDER]}"
WORK=$(CDPATH= cd -- "${2:-$ROOT/work}" && pwd)
GAME=$(CDPATH= cd -- "${3:-$ROOT/dist/switch/stardew}" && pwd)
IMAGE="${BUILD_IMAGE:-ounce-devkit:latest}"
DOTNET="$WORK/sts2/work/dotnet-sdk/dotnet"
SMAPI="$WORK/smapi/src"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
SRC="$TMP/src"
TOP="$TMP/zip"
OUT="$TOP/switch/stardew"
mkdir -p "$SRC" "$OUT/runtime" "$OUT/smapi-internal" "$OUT/Mods" "$OUT/licenses"
(cd "$ROOT" && git ls-files -z | xargs -0 tar cf -) | tar xf - -C "$SRC"

echo "Building..."
docker run --rm -e JOBS="${JOBS:-8}" -e APP=stardew -v "$WORK/sts2:/work" -v "$SRC:/proj" -w /proj "$IMAGE" sh /proj/tools/build-host.sh > "$TMP/host.log" 2>&1 || { tail -40 "$TMP/host.log" >&2; exit 1; }
for p in StardewLauncher SmapiSwitch SwitchTweaks; do
    "$DOTNET" build "$SRC/managed/$p/$p.csproj" -c Release --nologo -v quiet -p:DebugType=none \
        -p:PathMap="$SRC=/src" -p:GameDir="$GAME" -p:SmapiBin="$SMAPI/SMAPI/bin/Release"
done

cp "$SRC/host/stardew.nro" "$SRC/managed/StardewLauncher/bin/Release/net9.0/StardewLauncher.dll" "$OUT/"
cp "$WORK/runtime-9.0.7/"*.dll "$OUT/runtime/"

# SMAPI, as tools/package-smapi.sh lays it out
BIN="$SMAPI/SMAPI/bin/Release"
INTERNAL="$OUT/smapi-internal"
cp "$BIN/StardewModdingAPI.dll" "$OUT/"
for f in 0Harmony.dll Markdig.dll Mono.Cecil.dll Mono.Cecil.Mdb.dll Mono.Cecil.Pdb.dll MonoMod.Common.dll \
         Newtonsoft.Json.dll Pathoschild.Http.Client.dll Pintail.dll TMXTile.dll SMAPI.Toolkit.dll \
         SMAPI.Toolkit.CoreInterfaces.dll System.Net.Http.Formatting.dll; do
    cp "$BIN/$f" "$INTERNAL/"
done
cp -R "$BIN/i18n" "$INTERNAL/"
cp "$BIN/SMAPI.blacklist.json" "$INTERNAL/blacklist.json"
cp "$BIN/SMAPI.config.json" "$INTERNAL/config.json"
cp "$BIN/SMAPI.metadata.json" "$INTERNAL/metadata.json"
sed -n "/config.user.json\" <<'JSON'/,/^JSON\$/p" "$ROOT/tools/package-smapi.sh" | sed '1d;$d' > "$INTERNAL/config.user.json"
cp "$SRC/managed/SmapiSwitch/bin/Release/net9.0/SmapiSwitch.dll" "$INTERNAL/"
for mod in ConsoleCommands SaveBackup; do
    from="$SMAPI/SMAPI.Mods.$mod/bin/Release"
    [ -f "$from/$mod.dll" ] || from="$from/net6.0"
    mkdir -p "$OUT/Mods/$mod"
    cp "$from/$mod.dll" "$from/manifest.json" "$OUT/Mods/$mod/"
    [ -d "$from/i18n" ] && cp -R "$from/i18n" "$OUT/Mods/$mod/"
done
mkdir -p "$OUT/Mods/SwitchTweaks"
cp "$SRC/managed/SwitchTweaks/bin/Release/net6.0/SwitchTweaks.dll" "$SRC/managed/SwitchTweaks/manifest.json" "$OUT/Mods/SwitchTweaks/"

# licences
L="$OUT/licenses"
cp "$ROOT/LICENSE" "$L/OunceDew-Valley-MIT.txt"
cp "$WORK/sts2/work/dotnet-runtime/LICENSE.TXT" "$L/dotnet-MIT.txt"
cp "$WORK/sts2/work/dotnet-runtime/THIRD-PARTY-NOTICES.TXT" "$L/dotnet-third-party.txt"
docker run --rm -v "$L:/out" "$IMAGE" sh -c '
    D=/opt/devkitpro; P=$D/portlibs
    cp $D/libounce/licenses/*.txt $P/switch2/share/licenses/kaihen/kaihen-ISC.txt /out/
    cp $P/switch2/share/licenses/ouncevk/mesa-license.rst /out/ouncevk-mesa.txt
    cp $P/switch/licenses/switch-libpng/LICENSE /out/libpng.txt
    cp $P/switch/licenses/switch-zlib/LICENSE /out/zlib.txt
    cp $P/switch/licenses/switch-libjpeg-turbo/LICENSE.md /out/libjpeg-turbo.txt
    sed -n "1,/\*\//p" $P/switch/include/SDL2/SDL.h > /out/SDL2-zlib.txt
    sed -n "1,/\*\//p" $P/switch/include/lz4.h > /out/lz4-BSD.txt
    cp /usr/share/common-licenses/LGPL-2.1 /out/OpenAL-Soft-LGPL-2.1.txt
    cp /usr/share/common-licenses/LGPL-3 /out/SMAPI-LGPL-3.0.txt
    cp /usr/share/common-licenses/GPL-3 /out/GPL-3.0.txt'
cat > "$L/README.txt" <<TXT
What's in this download, and where its source is. Nothing here is part of Stardew Valley.

OunceDew-Valley: MIT. https://github.com/DylanStrine/OunceDew-Valley (also how to build all of this yourself,
    including relinking stardew.nro with your own version of any library below)
.NET 9 (runtime/, and the runtime inside stardew.nro): MIT. Built with the Switch 2 compatibility code of
    https://github.com/asuasu/ounce-the-spire-2
SMAPI 4.5.2, by Pathoschild (StardewModdingAPI.dll, SMAPI.*.dll, Mods/ConsoleCommands, Mods/SaveBackup): LGPL-3.0,
    changed for the Switch 2. Source: https://github.com/Pathoschild/SMAPI, tag 4.5.2, plus patches/smapi/ in
    the repository above.
OpenAL Soft (inside stardew.nro): LGPL-2.1. https://github.com/kcat/openal-soft, as packaged by devkitPro
SDL2, zlib: zlib licence. libpng: libpng licence. libjpeg-turbo: IJG and BSD. lz4: BSD 2-clause. libnx, libounce, kaiHEN: ISC. mimalloc: MIT.
    Mesa and OunceVK: MIT and others, see ouncevk-mesa.txt

SMAPI's libraries (smapi-internal/), the same files as in SMAPI's own download:
    Harmony (Andreas Pardeike), MonoMod.Common (0x0ade), Mono.Cecil (Jb Evain), Newtonsoft.Json (James Newton-King),
    Pathoschild.Http.Client (Pathoschild): MIT
    Pintail (Nanoray): https://github.com/Nanoray-pl/Pintail   TMXTile (Platonymous): https://github.com/Platonymous/TMXTile
    Markdig (Alexandre Mutel): BSD 2-clause   System.Net.Http.Formatting (Microsoft): .NET Library licence
TXT

cat > "$TOP/INSTALL.txt" <<TXT
OunceDew-Valley $VERSION: Stardew Valley 1.6 with SMAPI 4.5.2 on a Nintendo Switch 2 with kaiHEN.

No game files are included. You need your own copy of Stardew Valley 1.6.15, the macOS version from Steam.
https://github.com/DylanStrine/OunceDew-Valley says how to get that exact version.

1. Copy the "switch" folder of this download to the root of your SD card, so that you have
   /switch/stardew/stardew.nro.

2. Open your game's folder: Steam/steamapps/common/Stardew Valley. (In Steam, right-click Stardew Valley > Manage >
   Browse local files. If it shows as an app, right-click it > Show Package Contents.)

3. Copy the whole Contents folder (about 700 MB) into /switch/stardew/, so that you have
   /switch/stardew/Contents/MacOS and /switch/stardew/Contents/Resources.

4. Start kaiHEN, open hbmenu by holding R while launching a game, and run stardew. The first start moves the game's
   files into the right place, and takes longer. If any are missing, a message says which.

The first start also deletes the rest of /switch/stardew/Contents from the SD card, since it's only for Macs. (Copy the
folder, don't move it, so that your game on the computer stays complete.) If you have mods on your Mac, they stay in
/switch/stardew/Contents/MacOS/Mods: move the ones you want to /switch/stardew/Mods.
The game's chicken icon shows the next time you open hbmenu.

Mods go in /switch/stardew/Mods/. Without SMAPI and mods: put an empty vanilla.txt in /switch/stardew/.
To update, back up /switch/stardew/home (your saves), then do step 1 again and overwrite. Keep the rest
(with App.icns still there, the new version gets the icon too).
Never share your finished /switch/stardew folder: it has the game's files in it.
TXT

# nothing of the game's (by name in the app folder, and by content anywhere), and nothing about this computer
find "$TOP" -name .DS_Store -delete
(cd "$GAME" && find Content -type f -print0 | xargs -0 shasum -a 256; for f in *.dll "Stardew Valley.deps.json" StardewModdingAPI.deps.json; do case "$f" in StardewLauncher.dll|StardewModdingAPI.dll) ;; *) shasum -a 256 "$f";; esac; done) | cut -d' ' -f1 | sort -u > "$TMP/game"
[ -s "$TMP/game" ]
(cd "$TOP" && find . -type f -print0 | xargs -0 shasum -a 256) | sort > "$TMP/ours"
if grep -F -f "$TMP/game" "$TMP/ours" >&2; then echo "These are the game's files: no zip made." >&2; exit 1; fi
if grep -ralE "/Users/|$(id -un)/" "$TOP" | grep -v "/runtime/\|/smapi-internal/\(0Harmony\|Markdig\|Mono\|Newton\|Patho\|Pintail\|TMX\|System\)" >&2; then echo "These have paths of this computer in them: no zip made." >&2; exit 1; fi

ZIP="$WORK/release/OunceDew-Valley-$VERSION.zip"
mkdir -p "$WORK/release"
rm -f "$ZIP"
(cd "$TOP" && zip -qr9X "$ZIP" INSTALL.txt switch)
echo "Made $ZIP ($(du -h "$ZIP" | cut -f1)); SHA-256 $(shasum -a 256 "$ZIP" | cut -d' ' -f1)"
