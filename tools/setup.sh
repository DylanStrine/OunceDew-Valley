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
RUNTIME_URL="https://www.nuget.org/api/v2/package/Microsoft.NETCore.App.Runtime.osx-arm64/$DOTNET_VERSION"
RUNTIME_SHA256=461c32b22a6fe2f31849cce1e7cb1c75964e5b46cc9208d91a654d42d9209202
RUNTIME_COUNT=169   # managed assemblies in lib/net9.0 of that package

pkg_ok() {
    [ -s "$1" ] && unzip -tq "$1" >/dev/null 2>&1 &&
        [ "$(shasum -a 256 "$1" | cut -d' ' -f1)" = "$RUNTIME_SHA256" ]
}

if [ ! -f "$RUNTIME_OUT/System.Private.CoreLib.dll" ] ||
   [ "$(ls "$RUNTIME_OUT"/*.dll 2>/dev/null | wc -l | tr -d ' ')" -lt "$RUNTIME_COUNT" ]; then
    mkdir -p "$WORK/download"
    PKG="$WORK/download/runtime.osx-arm64.$DOTNET_VERSION.nupkg"
    if ! pkg_ok "$PKG"; then
        n=1
        while :; do
            echo "Downloading the .NET $DOTNET_VERSION runtime pack (attempt $n)..."
            rm -f "$PKG.part"
            if curl -fsSL --retry 3 --connect-timeout 30 -o "$PKG.part" "$RUNTIME_URL" &&
               pkg_ok "$PKG.part"; then
                mv "$PKG.part" "$PKG"
                break
            fi
            if [ "$n" -ge 4 ]; then
                echo "error: couldn't download a valid runtime pack from $RUNTIME_URL" >&2
                echo "       (expected SHA-256 $RUNTIME_SHA256; check your network or proxy)" >&2
                rm -f "$PKG.part"
                exit 1
            fi
            n=$((n + 1))
            sleep $((n * 5))
        done
    fi
    rm -rf "$WORK/download/pack" "$RUNTIME_OUT"
    mkdir -p "$WORK/download/pack" "$RUNTIME_OUT"
    (cd "$WORK/download/pack" && unzip -q "$PKG")
    # Every managed assembly, System.Private.CoreLib included, is in lib/net9.0.
    cp "$WORK/download/pack/runtimes/osx-arm64/lib/net9.0/"*.dll "$RUNTIME_OUT/"
    if [ ! -f "$RUNTIME_OUT/System.Private.CoreLib.dll" ] ||
       [ "$(ls "$RUNTIME_OUT"/*.dll | wc -l | tr -d ' ')" -lt "$RUNTIME_COUNT" ]; then
        echo "error: the runtime pack's layout isn't as expected; see $WORK/download/pack" >&2
        exit 1
    fi
fi
echo "Runtime assemblies: $(ls "$RUNTIME_OUT" | wc -l | tr -d ' ') files in $RUNTIME_OUT"

cat <<EOF

Setup complete. Next:
  make coreclr    # builds the Switch 2 CoreCLR (slow the first time)
  make            # builds the NRO and the test DLL, then packages dist/switch/dotnet-hello
EOF
