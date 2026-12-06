#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One command to build Ouncedew-Valley on your Mac (the Makefile does the work underneath).

    python3 build.py                       # build everything (skips what's already done)
    python3 build.py --sd /Volumes/SDCARD  # ... then copy it to a mounted SD card
    python3 build.py --no-mods             # without SMAPI (plain game)
    python3 build.py --game "/path/to/Stardew Valley.app/Contents/MacOS"
    python3 build.py --clean               # redo every step

Only the standard library is used. Pillow (pip3 install pillow) is optional: with it, the
hbmenu icon is the game's logo instead of the small Mac app icon.
"""

import argparse
import os
import platform
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.abspath(__file__))
WORK = os.path.join(ROOT, "work")
DIST = os.path.join(ROOT, "dist", "switch", "stardew")
CORECLR = os.path.join(WORK, "sts2", "build", "coreclr-switch2")
RUNTIME_SRC = os.path.join(WORK, "sts2", "work", "dotnet-runtime")
GAME_CANDIDATES = [
    "~/Library/Application Support/Steam/steamapps/common/Stardew Valley/Contents/MacOS",
    "/Applications/Stardew Valley.app/Contents/MacOS",
    "~/Applications/Stardew Valley.app/Contents/MacOS",
]
MIN_FREE_GB = 30


def say(msg):
    print(f"\033[1m==> {msg}\033[0m", flush=True)


def fail(msg):
    print(f"\n\033[31mError:\033[0m {msg}", file=sys.stderr)
    sys.exit(1)


def quiet(*cmd):
    return subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0


def newest(paths):
    """The newest modification time of the files under these paths (0 if none)."""
    t = 0.0
    for p in paths:
        p = os.path.join(ROOT, p)
        if os.path.isfile(p):
            t = max(t, os.path.getmtime(p))
        for d, dirs, files in os.walk(p):
            dirs[:] = [x for x in dirs if x not in ("bin", "obj")]
            for f in files:
                t = max(t, os.path.getmtime(os.path.join(d, f)))
    return t


def mtime(path):
    path = os.path.join(ROOT, path)
    return os.path.getmtime(path) if os.path.exists(path) else 0.0


def find_game(given):
    for c in ([given] if given else GAME_CANDIDATES):
        c = os.path.expanduser(c)
        if os.path.isfile(os.path.join(c, "Stardew Valley.dll")):
            return c
    if given:
        fail(f"no Stardew Valley at {given} (it should be the game's Contents/MacOS folder).")
    fail("couldn't find your Stardew Valley install. Pass its Contents/MacOS folder with\n"
         "  --game \"/path/to/Stardew Valley.app/Contents/MacOS\"")


def check_prerequisites():
    say("Checking what's needed")
    if platform.system() != "Darwin":
        fail("this builds on a Mac only.")
    if " " in ROOT:
        fail(f"the folder path has a space in it:\n  {ROOT}\n"
             "The build tools (make, Docker) can't handle that. Move or rename the folder to a path\n"
             "without spaces, for example ~/OunceDew-Valley, and run build.py there.")
    if platform.machine() != "arm64":
        print("    note: not an Apple Silicon Mac; the build expects one and may not work.")
    for tool in ("git", "curl", "make", "docker", "unzip"):
        if not shutil.which(tool):
            hint = " Install Docker Desktop." if tool == "docker" else " Install Xcode's command line tools: xcode-select --install" if tool in ("git", "make") else ""
            fail(f"'{tool}' isn't installed.{hint}")
    if not quiet("docker", "info"):
        fail("Docker isn't running. Start Docker Desktop, wait until it says it's running, and try again.")
    free_gb = shutil.disk_usage(ROOT).free / 1e9
    if free_gb < MIN_FREE_GB and not os.path.isfile(os.path.join(CORECLR, "dlls/mscoree/coreclr/libcoreclr_static.a")):
        fail(f"only {free_gb:.0f} GB free here; the first build needs about {MIN_FREE_GB} GB.")


def make(target, game=None):
    cmd = ["make", target] + ([f"GAME={game}"] if game else [])
    start = time.time()
    if subprocess.run(cmd, cwd=ROOT).returncode != 0:
        fail(f"'{' '.join(cmd)}' failed (see the output above). The README's Troubleshooting\n"
             "section covers the usual causes; fix it and run build.py again to carry on.")
    print(f"    done in {time.time() - start:.0f} s")


# Each step: (name, make target, is it done already?, needs the game path)
def steps(game, mods):
    patches = sorted(p for p in os.listdir(os.path.join(ROOT, "patches")) if p.endswith(".patch"))
    stamp = os.path.join(RUNTIME_SRC, ".ounce-applied-patches")
    applied = open(stamp).read().split() if os.path.isfile(stamp) else []
    nro = "host/stardew.nro"
    launcher = "managed/StardewLauncher/bin/Release/net9.0/StardewLauncher.dll"
    out = [
        ("One-time setup: runtime sources, .NET SDK, Docker images", "setup",
         lambda: os.path.isdir(os.path.join(WORK, "sts2", ".git"))
         and os.path.isfile(os.path.join(WORK, "sts2", "work", "dotnet-sdk", "dotnet"))
         and os.path.isfile(os.path.join(WORK, "runtime-9.0.7", "System.Private.CoreLib.dll"))
         and quiet("docker", "image", "inspect", "ounce-devkit:latest"), False),
        ("The .NET runtime for the Switch 2 (slow the first time)", "coreclr",
         lambda: os.path.isfile(os.path.join(CORECLR, "dlls/mscoree/coreclr/libcoreclr_static.a"))
         and all(p in applied for p in patches), False),
        ("The app (stardew.nro)", "host-stardew",
         lambda: mtime(nro) > newest(["host/source", "host/source-mg", "host/Makefile", "tools/game_icon.sh", "tools/build-host.sh"]), True),
        ("The launcher", "managed-stardew",
         lambda: mtime(launcher) > newest(["managed/StardewLauncher"]), False),
        ("The game files from your install", "package-stardew",
         lambda: os.path.isfile(os.path.join(DIST, "Stardew Valley.dll"))
         and mtime("dist/switch/stardew/stardew.nro") >= mtime(nro)
         and mtime("dist/switch/stardew/StardewLauncher.dll") >= mtime(launcher), True),
    ]
    if mods:
        out.append(("SMAPI and its Switch parts", "smapi",
                    lambda: os.path.isfile(os.path.join(DIST, "StardewModdingAPI.dll"))
                    and mtime("dist/switch/stardew/StardewModdingAPI.dll") > newest(["patches/smapi", "managed/SmapiSwitch", "managed/SwitchTweaks"])
                    and mtime("dist/switch/stardew/StardewLauncher.dll") >= mtime(launcher), False))
    return out


def copy_to_sd(sd, mods):
    if not os.path.isdir(sd):
        fail(f"{sd} isn't there. Is the SD card mounted? (It shows up under /Volumes.)")
    dest = os.path.join(sd, "switch", "stardew")
    say(f"Copying to {dest}")
    os.makedirs(dest, exist_ok=True)
    # never touch saves and settings (home/), the map cache, logs, mod settings, or other mods
    cmd = ["rsync", "-rt", "--modify-window=2",
           "--exclude", "home/", "--exclude", "cache/", "--exclude", "*.log",
           "--exclude", "Mods/*/config.json", DIST + "/", dest + "/"]
    if subprocess.run(cmd).returncode != 0:
        fail("copying to the SD card failed.")
    if not mods and os.path.isfile(os.path.join(dest, "StardewModdingAPI.dll")) and not os.path.exists(os.path.join(dest, "vanilla.txt")):
        print("    note: SMAPI from an earlier copy is still on the card; add an empty vanilla.txt there to play without it.")
    print("    Copied. Your saves and settings in switch/stardew/home/ were left alone.")


def main():
    ap = argparse.ArgumentParser(description="Build Ouncedew-Valley (Stardew Valley + SMAPI for Switch 2 homebrew).")
    ap.add_argument("--game", help="your Stardew Valley's Contents/MacOS folder (found automatically if it's in the usual place)")
    ap.add_argument("--sd", metavar="/Volumes/NAME", help="copy the result to this mounted SD card")
    ap.add_argument("--no-mods", action="store_true", help="don't build SMAPI (play the plain game)")
    ap.add_argument("--clean", action="store_true", help="redo every step, even ones already done")
    args = ap.parse_args()

    check_prerequisites()
    game = find_game(args.game)
    print(f"    game: {game}")
    default_game = os.path.expanduser(GAME_CANDIDATES[0])
    game_arg = None if os.path.realpath(game) == os.path.realpath(default_game) else game

    if args.clean:
        say("Cleaning old build output")
        make("clean")
    todo = steps(game, not args.no_mods)
    for i, (name, target, done, needs_game) in enumerate(todo, 1):
        if not args.clean and done():
            say(f"[{i}/{len(todo)}] {name}: already done")
            continue
        say(f"[{i}/{len(todo)}] {name}")
        make(target, game_arg if needs_game else None)

    say(f"Built: {os.path.relpath(DIST, ROOT)}")
    if args.sd:
        copy_to_sd(args.sd, not args.no_mods)
    else:
        print("\nCopy the whole dist/switch/stardew folder to switch/stardew on your SD card (or run again with\n"
              "--sd /Volumes/YOUR_CARD). Keep the card's switch/stardew/home folder: it has your saves.")
    print("On the Switch: start kaiHEN, open hbmenu by holding R while launching a game, and run stardew.")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        fail("stopped.")
