#!/bin/sh
# SPDX-License-Identifier: MIT
# Gets SMAPI's source (work/smapi) at the given tag and applies the Switch 2 changes to it
# (patches/smapi; not the runtime patches in patches/*.patch). Run by `make smapi-source`.
# A checkout of another version, from before an update, is kept as work/smapi-<version>.
set -eu
TAG=$1
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
cd "$ROOT/work"

if [ -d smapi ]; then
    have=$(sed -n 's:.*<Version>\(.*\)</Version>.*:\1:p' smapi/build/common.targets | head -n 1)
    if [ "$have" != "$TAG" ]; then
        if [ -e "smapi-$have" ]; then
            echo "work/smapi is SMAPI $have, but this needs $TAG, and work/smapi-$have already exists: rename one of them" >&2
            exit 1
        fi
        echo "work/smapi is SMAPI $have; keeping it as work/smapi-$have"
        mv smapi "smapi-$have"
    fi
fi
[ -d smapi ] || git clone --depth 1 --branch "$TAG" https://github.com/Pathoschild/SMAPI.git smapi

cd smapi
for p in "$ROOT"/patches/smapi/*.patch; do
    if git apply --check "$p" 2>/dev/null; then
        git apply "$p"
    elif git apply --check -R "$p" 2>/dev/null; then
        echo "$p: already applied"
    else
        echo "$p doesn't apply to work/smapi: rename that folder and run this again" >&2
        exit 1
    fi
done
