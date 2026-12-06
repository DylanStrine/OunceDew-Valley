#!/bin/sh
# SPDX-License-Identifier: MIT
#
# One-time setup on your Mac (Apple Silicon recommended, Docker running):
#   1. Fetches ounce-the-spire-2 at a pinned commit into work/sts2, and the parts of its
#      toolchain this project uses (ounce-devkit, libounce, the CoreCLR fork) plus the .NET SDK.
#      (Its own tools/setup.sh also fetches Godot, Spine and more for Slay the Spire 2, which
#      this project doesn't use, so those are skipped.)
#   2. Builds the ounce-devkit:latest Docker image (compilers, libounce, OunceVK, libkaihen).
#   3. Downloads the .NET 9.0.7 runtime pack (osx-arm64) and keeps its managed assemblies,
#      which must match the CoreCLR fork's version exactly.
#
# PREBUILT=1 skips the CoreCLR fork's source (about 2 GB): build.py sets it when it will
# download the prebuilt runtime (see tools/prebuilt.py) instead of building it.
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
WORK="$ROOT/work"
STS2="$WORK/sts2"
DOTNET_VERSION=9.0.7
SDK_VERSION=9.0.302
# Pinned commits (the same as ounce-the-spire-2's tools/setup.sh at STS2_COMMIT).
# tools/prebuilt.py reads these lines: a prebuilt runtime is only used for the same commits.
STS2_COMMIT=9aceb54fe29cd688bf0b4abd5753399e48dbaf49
DEVKIT_COMMIT=5e957599bd498643d82e5470aec80da67a12685d
RUNTIME_COMMIT=d68097cdd2f7d6baf21da89523f998c45b2e515d
LIBOUNCE_COMMIT=086e0be5db43ac5aed79f0c1e359f823286ee82c

# fetch_repo DIR URL COMMIT: a shallow checkout of one commit (kept as it is if already there).
fetch_repo() {
    dir=$1 url=$2 commit=$3
    if [ -e "$dir/.git" ] && git -C "$dir" rev-parse HEAD >/dev/null 2>&1; then
        current=$(git -C "$dir" rev-parse HEAD)
        if [ "$current" = "$commit" ]; then
            echo "$(basename "$dir"): already at $commit"
        else
            echo "$(basename "$dir"): keeping existing checkout at $current"
        fi
        return
    fi
    mkdir -p "$dir"
    git -C "$dir" init -q
    git -C "$dir" remote get-url origin >/dev/null 2>&1 || git -C "$dir" remote add origin "$url"
    n=1
    until git -C "$dir" fetch --depth 1 origin "$commit"; do
        [ "$n" -ge 3 ] && { echo "error: couldn't fetch $url" >&2; exit 1; }
        n=$((n + 1)); sleep 5
    done
    git -C "$dir" checkout -q --detach FETCH_HEAD
}

mkdir -p "$STS2"
fetch_repo "$STS2" https://github.com/asuasu/ounce-the-spire-2.git "$STS2_COMMIT"
fetch_repo "$STS2/work/ounce-devkit" https://github.com/ouncebrew/ounce-devkit.git "$DEVKIT_COMMIT"
fetch_repo "$STS2/work/libounce" https://github.com/asuasu/libounce.git "$LIBOUNCE_COMMIT"
if [ "${PREBUILT:-0}" = 1 ]; then
    echo "dotnet-runtime: skipped (the prebuilt runtime is downloaded instead)"
else
    # A prebuilt runtime leaves only headers here, without .git: replace them with the checkout.
    if [ -d "$STS2/work/dotnet-runtime" ] && [ ! -e "$STS2/work/dotnet-runtime/.git" ]; then
        rm -rf "$STS2/work/dotnet-runtime"
    fi
    fetch_repo "$STS2/work/dotnet-runtime" https://github.com/asuasu/dotnet-runtime-ounce.git "$RUNTIME_COMMIT"
fi

# The .NET SDK, for the launcher and SMAPI (installed where ounce-the-spire-2 keeps it).
SDK="$STS2/work/dotnet-sdk"
if [ ! -x "$SDK/dotnet" ] || [ "$("$SDK/dotnet" --version 2>/dev/null)" != "$SDK_VERSION" ]; then
    curl -fsSL --retry 3 https://dot.net/v1/dotnet-install.sh -o "$STS2/work/dotnet-install.sh"
    sh "$STS2/work/dotnet-install.sh" --version "$SDK_VERSION" --install-dir "$SDK"
fi

# The build image. (ounce-the-spire-2's "make image" also builds its Godot engine image,
# which this project doesn't use.)
docker build -t ounce-devkit:latest "$STS2/work/ounce-devkit"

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
echo "Setup complete."
