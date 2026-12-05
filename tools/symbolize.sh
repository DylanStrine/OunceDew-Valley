#!/bin/sh
# Usage: tools/symbolize.sh <offset>...   (the host+0x... offsets from a CRASH: report in native.log)
# Prints the function and source line in host/stardew.elf for each.
exec docker run --rm -v "$(cd "$(dirname "$0")/.." && pwd):/proj" -w /proj ounce-devkit:latest \
    aarch64-none-elf-addr2line -f -C -i -p -e "host/${APP:-stardew}.elf" "$@"
