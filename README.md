# Ouncedew-Valley

Run the PC (macOS) release of **Stardew Valley 1.6** with **SMAPI 4.5.2** and mods on a
**Nintendo Switch 2**, as kaiHEN homebrew. No emulation: the game's own .NET code runs on a
patched CoreCLR 9 (the Switch 2 runtime from
[ounce-the-spire-2](https://github.com/asuasu/ounce-the-spire-2)).

> **No game files are included.** You need **your own copy** of Stardew Valley (the macOS version
> from Steam). Once it's installed, `/switch/stardew` on the SD card contains the game's files, and
> so does `dist/switch/stardew` if you build it yourself: never upload or share those folders.

## Quick install (no building)

You need a Switch 2 that can run kaiHEN, an SD card with about 1 GB free, and the macOS version of
Stardew Valley 1.6.15 (see [Getting the game](#getting-the-game)).

1. Download `OunceDew-Valley-VERSION.zip` from the
   [Releases](https://github.com/DylanStrine/OunceDew-Valley/releases) page and unzip it.
2. Copy its `switch` folder to the root of the SD card.
3. Copy the whole `Contents` folder of your game (`Steam/steamapps/common/Stardew Valley/Contents`)
   into `/switch/stardew/` on the SD card. Copy it, don't move it.
4. Start kaiHEN, open hbmenu **by holding R while launching a game**, and run **stardew**.

The first start takes longer. It moves the game's files into the right place, deletes the Mac-only
files from the SD card, and gives the app the game's chicken icon (it shows the next time you open
hbmenu). If any of the game's files are missing, a message says which. SMAPI is included; mods go in
`/switch/stardew/Mods/`.

To update, back up `/switch/stardew/home/` (your saves), then do steps 1 and 2 again and overwrite.

The rest of this page also covers building everything yourself.

## Requirements for building

- A Mac, ideally Apple Silicon.
- **Docker Desktop**, running.
- **Git, curl, Python 3**, and many gigabytes of free disk space.
- **Stardew Valley 1.6, Steam macOS version**, installed on that Mac.
- **A Switch 2 that can run kaiHEN** (developed on firmware 23.0.1), and an SD card with about
  1 GB free.

## Getting the game

This repository contains source code and scripts only:

- the native host app (`host/`), with the Switch 2 compatibility code and the loading screen;
- the managed launcher, SmapiSwitch (Harmony and SMAPI support) and the Switch Tweaks mod
  (`managed/`), plus two small test apps (HelloSwitch2, HelloMonoGame);
- the CoreCLR and SMAPI patches (`patches/`);
- the build scripts and developer tools (`build.py`, `Makefile`, `tools/`: setup, packaging,
  icon and loading-screen makers, a crash symbolizer, and helpers for inspecting your own game's
  DLLs), and the documentation (`docs/`).

It has no game files, no game art and no decompiled game code, and neither do its Releases: the zip
has the app, the Switch 2 runtime and SMAPI, and the prebuilt runtime is only for building. You must
supply your own legally owned Steam copy of Stardew Valley.

Installing the game with Steam on your Mac is enough. You can also download the exact macOS
Steam version this project was tested with (**1.6.15**) using
[DepotDownloader](https://github.com/SteamRE/DepotDownloader). For that you need a Steam
account that owns the game. Use this command:

```sh
depotdownloader -app 413150 -depot 413152 -manifest 2618652301291810021 -username <user> -dir ~/StardewValley-1.6.15
```

For the quick install, use the `Contents` folder in there. build.py doesn't look in that folder by
itself, so pass it:
`python3 build.py --game ~/StardewValley-1.6.15/Contents/MacOS`.

## Building

Clone the repository (to a folder whose path has no spaces) and run one command in its folder:

```sh
git clone https://github.com/DylanStrine/OunceDew-Valley.git
cd OunceDew-Valley
python3 build.py
```

It checks what's needed, finds your game, and builds everything. The first run downloads the
build tools and a prebuilt Switch 2 runtime, which takes a while; later runs skip what's already
done. For a faster build, give Docker Desktop more CPUs and memory (Settings > Resources; at
least 4 CPUs and 8 GB). Useful options:

| Option | Effect |
|---|---|
| `--sd /Volumes/NAME` | Copy the result to your mounted SD card when done (your saves are left alone). |
| `--no-mods` | Build without SMAPI, for the plain game. |
| `--game "/path/to/Stardew Valley.app/Contents/MacOS"` | Use a game install that isn't in the usual place. |
| `--clean` | Redo every step. |
| `--from-source` | Compile the Switch 2 runtime instead of downloading it (slower; needs about 30 GB). |

Under the hood it runs `make setup`, downloads the runtime (or runs `make coreclr`), then
`make host-stardew`, `make managed-stardew`, `make package-stardew` and `make smapi`, which you
can also run yourself.

## Installing your own build on the SD card

Copy the whole `dist/switch/stardew` folder to `sdmc:/switch/stardew` (or use `--sd`). Then start kaiHEN, open
hbmenu **by holding R while launching a game**, and run **stardew**. The first launch takes
longer.

For later updates, copy only the files that changed. Saves and settings are in
`sdmc:/switch/stardew/home/`: back that folder up before updating.

## Playing without mods

Mods are optional:

- **SMAPI with no mods:** just don't add any. You can add mods later.
- **No SMAPI at all:** build with `--no-mods`, or put an empty `vanilla.txt` in
  `sdmc:/switch/stardew/`. The game also starts much faster this way.

## Mods

Unzip each mod into `sdmc:/switch/stardew/Mods/`, as on a PC. Mods with native libraries
(`.dylib`, `.so` or native `.dll` files) won't work, and mods that need Steam or the network
can't use them. Expect small hitches the first time a mod's feature is used.

### Tested mods

These are the only mods tested so far, all together. Others may or may not work.

| Mod | Version |
|---|---|
| Content Patcher | 2.9.1 |
| SpaceCore | 1.28.4 |
| Farm Type Manager (FTM) | 1.26.1 |
| Custom Companions | 5.1.0 |
| Stardew Valley Expanded (SMAPI component, Content Patcher pack and FTM pack) | 1.15.11 |
| Ridgeside Village (SMAPI component, Content Patcher, Custom Companions and FTM packs) | 2.5.17 |
| Console Commands and Save Backup (come with SMAPI) | 4.5.2 |
| Switch Tweaks (included, installed by `make smapi`) | 1.0.0 |

## Controls

- **Controllers:** Joy-Con and Pro Controller, as the game's gamepad controls. Buttons follow
  their labels (Switch A is the game's A).
- **Touchscreen:** tap to click; drag to hold; long press or two-finger tap to right-click.
- **USB keyboard and mouse** work too (US keyboard layout).

## Options

Create a file with one of these names in `sdmc:/switch/stardew/`:

| File | Effect |
|---|---|
| `vanilla.txt` | Start the game without SMAPI or mods. |
| `buttons.txt` (containing `position`) | Positional (Xbox-style) buttons: Switch B is the game's A. |
| `4k.txt` | **Experimental.** Docked, render at your TV's resolution (4K if the console's TV output is set to 4K) instead of 1080p. Everything keeps its usual size, just sharper. Docking and undocking while playing switches between 4K and 1080p. Needs SMAPI (it's done with the included Switch Tweaks mod). You can also set it in the game's options menu (Resolution), which makes or deletes this file. If 4K isn't smooth, pick 2560 x 1440 there (or put `1440` in the file): less than half the pixels. |
| `hz120.txt` | **Experimental.** Run the handheld screen at 120 Hz. The game still runs at 60 frames a second, but each frame shows up a little sooner. Uses more battery. |
| `novrr.txt` | Turn off variable refresh rate (VRR). It's on by default where the system supports it (the handheld screen), so a late frame shows as soon as it's ready instead of waiting for the next refresh. |
| `cpu_boost.txt` | Keep the faster CPU mode on while you play, not only while loading. Smoother with a big mod pack, but the graphics chip runs slower, and it uses more battery and gets warmer. Not used at 4K or 1440p, which need the graphics chip. |
| `gc_cores.txt` | **Experimental.** Clean up memory on four CPU cores at once instead of one, for shorter pauses. Uses more memory. Delete it if the game doesn't start or crashes. |
| `debug_logs.txt` | Detailed logs: slow frames and what caused them, timings, memory and compiling statistics. Off by default; turn it on before reporting a speed problem. |

## Logs

- `sdmc:/switch/stardew/native.log`: the app and runtime. Line 1 shows when the `.nro` was built.
- `sdmc:/switch/stardew/launcher.log`: start-up and errors.
- `sdmc:/switch/stardew/home/Library/Application Support/StardewValley/ErrorLogs/SMAPI-latest.txt`:
  SMAPI's log, with errors per mod.

These always have errors and the main start-up steps. For slow frames and timings, add `debug_logs.txt`
(see Options).

## Known issues

- **Exit to Desktop doesn't return cleanly.** Close the game from HOME instead. Starting the game
  a second time in the same hbmenu session isn't possible.
- **A buggy mod can crash the whole game** instead of SMAPI catching the error.
- **Some stutters remain** with large mods: warping between locations with many Content Patcher
  packs, and a few seconds' freeze on the black screen at the start of each day with Farm Type
  Manager.
- Steam features (achievements, Steam multiplayer) don't work.

## Troubleshooting

- **`make setup` fails with `'docker buildx build' requires 1 argument`:** the folder's path has
  a space in it (for example `OunceDew-Valley-main 2` from a ZIP download). Move it to a path
  without spaces, such as `~/OunceDew-Valley`. build.py now checks for this.
- **Builds fail with `image ounce-devkit:latest not found`:** the Docker images were deleted
  (for example by a Docker purge). Run `make setup` again.
- **The prebuilt runtime can't be downloaded:** build.py says why and builds it from source
  instead, which takes longer and needs more disk space.
- **build.py can't find your game:** pass `--game`; see [Building](#building).
- **Out of memory or the JIT fails at start-up:** open hbmenu by holding R on a game, not from the
  album.
- **Black screen or crash at start-up:** check native.log line 1 to make sure you copied the
  `.nro` you built, then try `vanilla.txt` to rule out a mod.
- **A mod fails to load:** see SMAPI's log, and remove mods one at a time to find the cause.

## Licences and credits

- This project's own code is MIT (see `LICENSE`).
- [ounce-the-spire-2](https://github.com/asuasu/ounce-the-spire-2) is used as the build source
  (fetched by `make setup`, not included here), under its own terms; at the time of writing it
  has no LICENSE file.
- The Switch 2 CoreCLR fork and .NET are MIT; libounce is ISC; devkitPro, SDL2, OpenAL Soft
  (LGPL-2.1), libpng, libjpeg-turbo, zlib, Mesa and OunceVK keep their own licences. They're used from the
  devkit, not included in this repository. The release zip has their licences in
  `switch/stardew/licenses/`.
- The prebuilt runtime that build.py downloads is the .NET runtime (MIT, with its third-party
  notices) compiled for the Switch 2, with ounce-the-spire-2's runtime compatibility code
  (`runtime/switch2`) compiled in; the .NET licence files are inside it. Details are in
  `docs/DETAILS.md`.
- [SMAPI](https://github.com/Pathoschild/SMAPI) is LGPL-3.0; it's built from source with our patch
  (`patches/smapi/`, LGPL-3.0). The release zip includes that build.
- No Nintendo SDK, keys or firmware are used or included.
- Stardew Valley is by ConcernedApe. You need your own copy; none of its files are part of this
  project.

Technical details (how it works, patches, the loading screen, tuning switches, reading crashes)
are in `docs/DETAILS.md`, and the development history is in `docs/DEVELOPMENT-NOTES.md`.
