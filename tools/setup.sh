#!/bin/sh
# SPDX-License-Identifier: MIT
#
# One-time setup on your Mac (Apple Silicon recommended, Docker running):
#   1. Fetches ounce-the-spire-2 at a pinned commit into work/sts2 and runs its own setup,
#      which fetches the Switch 2 CoreCLR fork, libounce fork, ounce-devkit and the .NET 9 SDK.
#   2. Builds the Docker images (ounce-devkit:latest and the STS2 engine image).
#   3. Downloads the .NET 9.0.7 runtime pack (osx-arm64) and keeps its managed assemblies,
#      which must match the CoreCLR fork's version exactly.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
WORK="$ROOT/work"
STS2="$WORK/sts2"
STS2_COMMIT=9aceb54fe29cd688bf0b4abd5753399e48dbaf49
DOTNET_VERSION=9.0.7

mkdir -p "$WORK"

if [ ! -d "$STS2/.git" ]; then
    git init "$STS2"
    git -C "$STS2" remote add origin https://github.com/asuasu/ounce-the-spire-2.git
    git -C "$STS2" fetch --depth 1 origin "$STS2_COMMIT"
    git -C "$STS2" checkout --detach FETCH_HEAD
else
    echo "work/sts2 exists at $(git -C "$STS2" rev-parse HEAD); leaving it"
fi

# Their setup pins dotnet-runtime-ounce, libounce, ounce-devkit and installs the .NET 9 SDK.
sh "$STS2/tools/setup.sh"

# Images: ounce-devkit:latest (compilers, libounce, OunceVK, libkaihen) and the engine image.
make -C "$STS2" image

# Managed BCL for the runtime directory on the SD card.
RUNTIME_OUT="$WORK/runtime-$DOTNET_VERSION"
if [ ! -f "$RUNTIME_OUT/System.Private.CoreLib.dll" ]; then
    mkdir -p "$WORK/download" "$RUNTIME_OUT"
    PKG="$WORK/download/runtime.osx-arm64.$DOTNET_VERSION.nupkg"
    curl -fsSL -o "$PKG" \
        "https://www.nuget.org/api/v2/package/Microsoft.NETCore.App.Runtime.osx-arm64/$DOTNET_VERSION"
    rm -rf "$WORK/download/pack" && mkdir -p "$WORK/download/pack"
    (cd "$WORK/download/pack" && unzip -q "$PKG")
    cp "$WORK/download/pack/runtimes/osx-arm64/lib/net9.0/"*.dll "$RUNTIME_OUT/"
    # System.Private.CoreLib ships next to the native runtime in the pack.
    cp "$WORK/download/pack/runtimes/osx-arm64/native/System.Private.CoreLib.dll" "$RUNTIME_OUT/"
fi
echo "Runtime assemblies: $(ls "$RUNTIME_OUT" | wc -l | tr -d ' ') files in $RUNTIME_OUT"

cat <<EOF

Setup complete. Next:
  make coreclr    # builds the Switch 2 CoreCLR (slow the first time)
  make            # builds the NRO and the test DLL, then packages dist/switch/dotnet-hello
EOF
