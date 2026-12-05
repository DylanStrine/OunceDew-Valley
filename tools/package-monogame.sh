#!/bin/sh
# SPDX-License-Identifier: MIT
# Lays out dist/switch/dotnet-monogame as it goes on the SD card under /switch/. Only our own
# test app, the .NET runtime and MonoGame's managed assembly: no game files.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT="$ROOT/dist/switch/dotnet-monogame"
BIN="$ROOT/managed/HelloMonoGame/bin/Release/net9.0"
rm -rf "$OUT"
mkdir -p "$OUT/runtime"
cp "$ROOT/host/dotnet-monogame.nro" "$OUT/"
cp "$ROOT/work/runtime-9.0.7/"*.dll "$OUT/runtime/"
cp "$BIN/HelloMonoGame.dll" "$BIN/MonoGame.Framework.dll" "$OUT/"
echo "Packaged $OUT"
echo "Copy the dotnet-monogame folder to sdmc:/switch/ and launch it from kaiHEN's hbmenu."
