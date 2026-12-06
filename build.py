#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""One command to build Ouncedew-Valley on your Mac (the Makefile does the work underneath).

    python3 build.py                       # build everything (skips what's already done)
    python3 build.py --sd /Volumes/SDCARD  # ... then copy it to a mounted SD card
    python3 build.py --no-mods             # without SMAPI (plain game)
    python3 build.py --game "/path/to/Stardew Valley.app/Contents/MacOS"
    python3 build.py --clean               # redo every step
    python3 build.py --from-source         # compile the Switch 2 runtime instead of downloading it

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

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "tools"))
import prebuilt  # noqa: E402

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
MIN_FREE_GB = 30          # building the runtime from source
MIN_FREE_GB_PREBUILT = 12  # with the prebuilt runtime
JOBS = 8                  # parallel compile jobs in Docker (set from Docker Desktop's resources)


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


def docker_resources():
    """Docker Desktop's CPUs and memory (GiB), or (0, 0) if unknown."""
    r = subprocess.run(["docker", "info", "--format", "{{.NCPU}} {{.MemTotal}}"],
                       capture_output=True, text=True)
    try:
        cpus, mem = r.stdout.split()
        return int(cpus), int(mem) / 2**30
    except ValueError:
        return 0, 0


def check_prerequisites(use_prebuilt):
    global JOBS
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
    cpus, mem = docker_resources()
    if cpus:
        # About 1 GB of memory per compile job; more jobs than that can run out of memory.
        JOBS = max(2, min(cpus, int(mem + 0.5)))
        print(f"    Docker: {cpus} CPUs, {mem:.0f} GB memory -> {JOBS} parallel jobs")
        if cpus < 4 or mem < 6:
            print("    note: Docker Desktop has little CPU or memory, which makes the build slow or\n"
                  "    makes it fail. In Docker Desktop, open Settings > Resources and give it at least\n"
                  "    4 CPUs and 8 GB of memory (more CPUs = faster), then Apply & restart.")
    need = MIN_FREE_GB_PREBUILT if use_prebuilt else MIN_FREE_GB
    free_gb = shutil.disk_usage(ROOT).free / 1e9
    if free_gb < need and not os.path.isfile(os.path.join(CORECLR, "dlls/mscoree/coreclr/libcoreclr_static.a")):
        fail(f"only {free_gb:.0f} GB free here; the first build needs about {need} GB.")


def make(target, game=None, env=None):
    cmd = ["make", target, f"JOBS={JOBS}"] + ([f"GAME={game}"] if game else [])
    start = time.time()
    if subprocess.run(cmd, cwd=ROOT, env=dict(os.environ, **(env or {}))).returncode != 0:
        fail(f"'{' '.join(cmd)}' failed (see the output above). The README's Troubleshooting\n"
             "section covers the usual causes; fix it and run build.py again to carry on.")
    print(f"    done in {time.time() - start:.0f} s")


def runtime_step(use_prebuilt):
    """The Switch 2 CoreCLR: the prebuilt download when there is one, else built from source."""
    if use_prebuilt:
        start = time.time()
        ok, why = prebuilt.fetch()
        if ok:
            print(f"    done in {time.time() - start:.0f} s")
            return
        print(f"    The prebuilt runtime can't be used ({why});\n    building it from source instead.")
    if not os.path.isdir(os.path.join(RUNTIME_SRC, ".git")):
        make("setup")  # fetches the runtime's source, which a prebuilt setup skips
    make("coreclr")


def runtime_done():
    if not os.path.isfile(os.path.join(CORECLR, "dlls/mscoree/coreclr/libcoreclr_static.a")):
        return False
    have = prebuilt.installed_id()
    if have is not None:
        return have == prebuilt.runtime_id()
    stamp = os.path.join(RUNTIME_SRC, ".ounce-applied-patches")
    applied = open(stamp).read().split() if os.path.isfile(stamp) else []
    return all(p in applied for p in prebuilt.patches())


# Each step: (name, what to run (a make target or a function), is it done already?, needs the game path)
def steps(game, mods, use_prebuilt):
    nro = "host/stardew.nro"
    launcher = "managed/StardewLauncher/bin/Release/net9.0/StardewLauncher.dll"
    out = [
        ("One-time setup: sources, .NET SDK, Docker image", "setup",
         lambda: os.path.isdir(os.path.join(WORK, "sts2", ".git"))
         and os.path.isfile(os.path.join(WORK, "sts2", "work", "dotnet-sdk", "dotnet"))
         and os.path.isfile(os.path.join(WORK, "runtime-9.0.7", "System.Private.CoreLib.dll"))
         and quiet("docker", "image", "inspect", "ounce-devkit:latest"), False),
        ("The .NET runtime for the Switch 2" + (" (prebuilt download)" if use_prebuilt else " (slow the first time)"),
         lambda: runtime_step(use_prebuilt), runtime_done, False),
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
    ap.add_argument("--from-source", action="store_true",
                    help="compile the Switch 2 runtime instead of downloading the prebuilt one")
    args = ap.parse_args()

    use_prebuilt = False
    if not args.from_source and not runtime_done():
        use_prebuilt, why = prebuilt.available()
        if not use_prebuilt:
            print(f"note: building the Switch 2 runtime from source ({why}).")
    check_prerequisites(use_prebuilt)
    game = find_game(args.game)
    print(f"    game: {game}")
    default_game = os.path.expanduser(GAME_CANDIDATES[0])
    game_arg = None if os.path.realpath(game) == os.path.realpath(default_game) else game

    if args.clean:
        say("Cleaning old build output")
        make("clean")
    todo = steps(game, not args.no_mods, use_prebuilt)
    started = time.time()
    for i, (name, what, done, needs_game) in enumerate(todo, 1):
        if not args.clean and done():
            say(f"[{i}/{len(todo)}] {name}: already done")
            continue
        say(f"[{i}/{len(todo)}] {name}")
        if callable(what):
            what()
        else:
            make(what, game_arg if needs_game else None,
                 {"PREBUILT": "1"} if what == "setup" and use_prebuilt else None)
    print(f"    (all steps: {(time.time() - started) / 60:.1f} min)")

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
