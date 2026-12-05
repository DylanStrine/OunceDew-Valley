#!/bin/sh
# SPDX-License-Identifier: MIT
# Lays out dist/switch/dotnet-hello exactly as it goes on the SD card under /switch/.
set -eu
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT="$ROOT/dist/switch/dotnet-hello"
rm -rf "$OUT"
mkdir -p "$OUT/runtime"
cp "$ROOT/host/dotnet-hello.nro" "$OUT/"
# Optional comparison build (for A/B tests), if one was linked.
for extra in "$ROOT"/host/dotnet-hello-*.nro; do [ -f "$extra" ] && cp "$extra" "$OUT/"; done
cp "$ROOT/work/runtime-9.0.7/"*.dll "$OUT/runtime/"
cp "$ROOT/managed/HelloSwitch2/bin/Release/net9.0/HelloSwitch2.dll" "$OUT/"
echo "Packaged $OUT"
echo "Copy the dotnet-hello folder to sdmc:/switch/ and launch it from kaiHEN's hbmenu."
