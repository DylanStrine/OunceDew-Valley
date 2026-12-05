# Ouncedew-Valley

Run the PC (macOS) release of **Stardew Valley 1.6** with **SMAPI 4.3.2** and mods on a
**Nintendo Switch 2**, as kaiHEN homebrew.

There is no emulation and no rewrite here. The game's own .NET assemblies run on a patched
**CoreCLR 9.0.7** (the Switch 2 runtime from
[ounce-the-spire-2](https://github.com/asuasu/ounce-the-spire-2)). A small native host
(an `.nro`) starts that runtime. MonoGame draws through SDL2 and OpenGL (OunceVK, Mesa's Zink on
Vulkan), and SMAPI's Harmony patching works through kaiHEN's JIT memory.

> **No game files are included or distributed.** This repository has only our own code, build
> scripts and patches. You build the package from **your own, legally owned copy** of Stardew
> Valley on your own Mac. The output in `dist/switch/stardew` holds the game's files: keep it to
> yourself and your SD card, and never upload or share it.

## Contents

- [Requirements](#requirements)
- [How it fits together](#how-it-fits-together)
- [Getting the sources](#getting-the-sources)
- [Building](#building)
- [Icon and loading screen](#icon-and-loading-screen)
- [Installing on the SD card](#installing-on-the-sd-card)
- [Playing without mods](#playing-without-mods)
- [Mods](#mods)
- [Controls](#controls)
- [Options (files in the app folder)](#options-files-in-the-app-folder)
- [Logs](#logs)
- [Known issues](#known-issues)
- [Troubleshooting](#troubleshooting)
- [Licences and credits](#licences-and-credits)

## Requirements

- **A Mac, ideally Apple Silicon.** The runtime build expects an AArch64 host, or a Docker setup
  that can run the AArch64 images.
- **Docker Desktop**, running. All native code is built inside the `ounce-devkit` image, which
  the setup builds locally: devkitPro-based Switch 2 compiler, libounce, OunceVK, libkaihen.
- **Git, curl, Python 3**, and plenty of free disk space: the checkouts, Docker images, SDK and
  runtime build take many gigabytes.
- The **.NET 9 SDK**. `make setup` installs it under `work/sts2/work/dotnet-sdk/`; you don't
  need your own.
- **Stardew Valley 1.6, Steam macOS version**, installed on that Mac. The packaging script reads
  the game's assemblies and `Content/` from
  `~/Library/Application Support/Steam/steamapps/common/Stardew Valley/Contents/MacOS` (or a
  path you give it).
- **A Switch 2 that can run kaiHEN** (developed on firmware 23.0.1), and an SD card with
  about 1 GB free.

## How it fits together

| Piece | Where it comes from | What it does |
|---|---|---|
| CoreCLR 9.0.7 for Switch 2 | `asuasu/dotnet-runtime-ounce` (via ounce-the-spire-2), plus our `patches/*.patch` | The .NET runtime and JIT, built as a static library. |
| .NET 9.0.7 base class library | Microsoft's `Microsoft.NETCore.App.Runtime.osx-arm64` 9.0.7 package from nuget.org | The managed framework DLLs in `runtime/` on the SD card. |
| Native host | `host/` | The `.nro`. It starts CoreCLR, provides SDL2, OpenAL, GL and input, answers the P/Invokes the game and MonoGame make, shows a loading screen, and logs to SD. |
| Launcher | `managed/StardewLauncher` | Sets up paths and starts SMAPI, or the plain game. |
| SmapiSwitch | `managed/SmapiSwitch` | Makes Harmony (MonoMod) work on .NET 9 and with kaiHEN's code memory. |
| SwitchTweaks | `managed/SwitchTweaks` (a SMAPI mod) | Console-specific adjustments; see [Mods](#mods). |
| SMAPI 4.3.2 | Built from source (`work/smapi`, tag 4.3.2) with `patches/smapi/switch2.patch` | The mod loader. |
| MonoGame | The game's own `MonoGame.Framework.dll` (3.8.0.1641) | The game's framework. The stage-2 test app uses the same version from NuGet. |
| Stardew Valley | **Your** macOS install | Copied into `dist/` by `make package-stardew`; never part of this repo. |

The host's source is in `host/source` (runtime start-up, logging, exit and thread handling, CPU
boost) and `host/source-mg` (SDL/MonoGame glue, touch/keyboard/mouse input, rumble, loading
screen, game-specific native stubs).

## Getting the sources

Clone this repository to `~/stardew-switch2` (any folder works; the commands below assume
that one) and run the one-time setup:

```sh
cd ~/stardew-switch2
make setup
```

`make setup` (`tools/setup.sh`):

1. Fetches [ounce-the-spire-2](https://github.com/asuasu/ounce-the-spire-2) at a pinned commit
   into `work/sts2` and runs its own setup. That fetches the Switch 2 CoreCLR fork
   (`dotnet-runtime-ounce`), the libounce fork, ounce-devkit and the .NET 9 SDK, on their pinned
   `sts2-switch2` branches.
2. Builds the Docker images: `ounce-devkit:latest` and the STS2 engine image.
3. Downloads the .NET 9.0.7 osx-arm64 runtime pack and keeps its managed DLLs in
   `work/runtime-9.0.7`. These must match the CoreCLR version exactly.

SMAPI is fetched later by `make smapi-source`, which clones
[Pathoschild/SMAPI](https://github.com/Pathoschild/SMAPI) at tag `4.3.2` into `work/smapi` and
applies `patches/smapi/*.patch`.

### Our patches

`make coreclr` applies every `patches/*.patch` to the runtime checkout once, in name order, and
records them in `work/sts2/work/dotnet-runtime/.ounce-applied-patches`. Details are in
`patches/README.md`.

| Patch | What it fixes |
|---|---|
| `coreclr-accept-x64-il-assemblies.patch` | The macOS game's own DLLs are IL-only but marked x64 (it runs under Rosetta there). The binder and loader accept them on arm64. |
| `coreclr-hostcodeheap-kaihen-staging.patch` | On kaiHEN, writes to code memory go to a staging copy and appear only when published. The code heap for DynamicMethods (which Harmony uses) read its free list back too early, so the first DynamicMethod threw OutOfMemoryException. |
| `coreclr-rwblock-exact-release.patch` | Several threads compiling at once could release another writer's mapping ("The RW block to unmap was not found"). Each writer now releases exactly its own block. |
| `coreclr-interleaved-backout-kaihen.patch` | Two threads creating DynamicMethods for the same module at once: the loser's backout wrote straight into read-only code memory and the process died silently. It now writes through the staging copy. |
| `patches/smapi/switch2.patch` | SMAPI: uses rooted paths for the game folder (the runtime reports `sdmc:/...`). Decodes mod PNGs with the host's native libpng (there is no native SkiaSharp on the console), falling back to MonoGame's managed decoder. Keeps a cache of mod maps converted from `.tmx` to `.tbin` in `cache/maps/`. Remembers which files content packs have asked about, instead of asking the SD card each time. Adds timing for the boot, assets, event handlers and frames, used by SwitchTweaks' hitch log. |

## Building

All commands run from `~/stardew-switch2` on the Mac. Native code builds inside Docker; managed
code uses the SDK from setup.

| Step | Command | Output |
|---|---|---|
| 1. Runtime (slow the first time) | `make coreclr` | `work/sts2/build/coreclr-switch2/` |
| 2. Optional: stage 1, the .NET test app | `make host managed package` (or just `make`) | `dist/switch/dotnet-hello/` |
| 3. Optional: stage 2, the MonoGame test app | `make monogame` | `dist/switch/dotnet-monogame/` |
| 4. Stardew host and launcher | `make host-stardew managed-stardew` | `host/stardew.nro`, `StardewLauncher.dll` |
| 5. Package the game from your install | `make package-stardew` | `dist/switch/stardew/` (game DLLs, `Content/`, runtime, host) |
| 6. SMAPI, SmapiSwitch, SwitchTweaks | `make smapi` | SMAPI added to `dist/switch/stardew/` |

Steps 2 and 3 aren't needed for the game. They're quick checks that the runtime, and then
graphics, sound and input, work on your console.

If your game isn't in the default Steam location, pass its `Contents/MacOS` folder:

```sh
make package-stardew GAME="/path/to/Stardew Valley.app/Contents/MacOS"
```

`make smapi` runs `smapi-build` (which runs `smapi-source` first), then `managed-stardew` and
`package-smapi`. It needs the game files already in `dist` (step 5), because SMAPI builds
against them.

After a change, rebuild only what changed. For example, `make host-stardew` after editing
`host/`, then copy the new `host/stardew.nro` (or rerun `make package-stardew`, which copies it
too). `make clean` removes the host builds, `dist/` and the managed build output.

## Icon and loading screen

The repository has no game art. Both the icon and the loading screen use the art of **your own
copy of the game**, read when you build or when the app starts:

- **Icon:** `make host-stardew` runs `tools/game_icon.sh`, which makes
  `host/icons/stardew-game.jpg` (256x256) from your install: the title-screen "STARDEW VALLEY"
  sign (`Content/LooseSprites/logo.xnb`, decoded with the host's XNB reader built for the Mac by
  `tools/xnb2rgba.c`) fitted to the width over a blue gradient. The build puts it in the `.nro`.
  That needs Pillow; without it, the Mac app icon (`Contents/Resources/App.icns`, enlarged) is
  used instead. Pass `GAME=...` as for `package-stardew` if your install isn't in the default
  Steam place. Without an install the build uses your own 256x256 JPEG at
  `host/icons/stardew.jpg` if there is one, else libnx's default icon.
- **Loading screen:** at start-up the host reads two of the game's own files from the SD card
  (`dist/` has them after `make package-stardew`) with a small XNB/LZX reader
  (`host/source-mg/xnb.c`):
  - the water tile from `Content/Maps/summer_beach.xnb` (the 16x16 tile at x 144, y 0), which
    fills the screen. It drifts up and slightly left, with an old-console scanline wobble, and
    neighbouring columns are staggered so the grid isn't obvious. It sits over a blue gradient
    fixed to the screen;
  - a few things lying in the water (rocks, pebbles, a bottle, specks) from
    `Content/Maps/spring_outdoorsTileSheet.xnb` (16x16 at x 352 y 1072, x 384 y 1056,
    x 384 y 960, x 368 y 1072), scattered sparingly under the ripples and tinted by the gradient.

  The status text and the bouncing dots are drawn on top. native.log says where the tile and
  sprites came from (`splash: water tile from summer_beach.xnb ...`). If those files can't be
  read, the screen falls back to the plain background.

### Changing the loading screen

`tools/make_splash.py` makes `host/source-mg/splash_data.h` (the status texts, a background,
and optional art), then rebuild with `make host-stardew`. Without that file the build uses
`host/source-mg/splash_data_default.h` (plain, with the game's water at run time).

```sh
# a picture of your own instead of the water, fitted to the middle with blurred sides
python3 tools/make_splash.py path/to/picture.jpg host/source-mg/splash_data.h
# the water, with your own gradient
python3 tools/make_splash.py --none host/source-mg/splash_data.h --gradient 00a2ff 2b4288 40
```

| Option | Meaning |
|---|---|
| `--none` | In place of the picture: no picture, only the water. |
| `--gradient FROM TO DEGREES` | The background gradient, top-left colour to bottom-right colour (default `00a2ff 2b4288 40`). |
| `--tile PATH` | A 16x16 tile used if the game's water tile can't be read (with a picture: the tile fills the sides). |
| `--tile-scale N` | Screen pixels per tile pixel (default 4). |
| `--stuff PATH` | A 16x16 sprite used if the game's sprites can't be read; repeat it for several. A picture without alpha (a JPEG) has its near-black background made see-through. |
| `--stuff-chance F` | How many of the 256x256 cells get a sprite, 0 to 1 (default 0.45). |

The script needs Pillow (`pip3 install pillow`). Pictures in `host/icons/` (`*.png`, `*.jpg`) and
`splash_data.h` are in `.gitignore`, so art you don't own never gets committed.

## Installing on the SD card

Copy the whole `dist/switch/stardew` folder to `sdmc:/switch/stardew`:

```
sdmc:/switch/stardew/
├── stardew.nro                 the host (launch this)
├── StardewLauncher.dll
├── runtime/                    .NET 9.0.7 framework (169 DLLs)
├── Stardew Valley.dll          ┐
├── StardewValley.GameData.dll  │
├── MonoGame.Framework.dll      │ the game's own assemblies,
├── xTile.dll, Lidgren.Network.dll, BmFont.dll, ...   │ copied from your install
├── Stardew Valley.deps.json    │
├── Content/                    ┘ (about 550 MB)
├── StardewModdingAPI.dll       ┐
├── StardewModdingAPI.deps.json │ SMAPI
├── smapi-internal/             ┘ (SMAPI's libraries, SmapiSwitch.dll, config)
├── Mods/                       ConsoleCommands, SaveBackup, SwitchTweaks, and your mods
└── home/                       created on first run: settings and saves
```

Then start kaiHEN, open hbmenu **by holding R while launching a game** (so the homebrew gets
full application memory and kaiHEN's JIT), and run **stardew**. A loading screen shows while
the runtime, SMAPI and the mods start; the first launch takes longer.

For later updates, copy only the files that changed. `Content/` and `runtime/` rarely do.

Saves and settings live under `sdmc:/switch/stardew/home/`. Back that folder up before you
update anything.

## Playing without mods

Mods are optional. Either way works:

- **SMAPI with no mods:** leave `Mods/` with only what `make smapi` puts there (ConsoleCommands,
  SaveBackup, SwitchTweaks). The game runs through SMAPI as usual, and you can add mods later.
- **No SMAPI at all:** put an empty `vanilla.txt` in `sdmc:/switch/stardew/`, or skip `make smapi`
  entirely (then only `make package-stardew` is needed). The launcher starts the plain game. It
  also starts much faster, since nothing has to load mods.

Your saves work in either mode, as long as they don't depend on content from a mod.

## Mods

Install SMAPI mods as on a PC: unzip each mod into `sdmc:/switch/stardew/Mods/`, one folder per
mod with its `manifest.json`. Content Patcher packs, framework mods (SpaceCore and others) and
large content mods (Ridgeside Village, for example) have been run this way.

- **Mods compile on first use.** SMAPI loads mods from memory, so their code is compiled by the
  JIT as it runs. Expect small hitches the first time a mod's feature is used.
- **Mods with native libraries** (anything that ships `.dylib`, `.so` or `.dll` native code)
  won't work.
- Mods that need Steam, the network or the desktop clipboard can't do those things here.

### Tested mods

These are the only mods tested so far, all together, with SMAPI 4.3.2 on the Switch 2 (from the
SMAPI log of the test setup). Other mods may well work, but haven't been tried; mods with native
code won't (see above).

| Mod | Version |
|---|---|
| Content Patcher | 2.9.1 |
| SpaceCore | 1.28.4 |
| Farm Type Manager (FTM) | 1.26.1 |
| Custom Companions | 5.1.0 |
| Stardew Valley Expanded (SMAPI component, Content Patcher pack and FTM pack) | 1.15.11 |
| Ridgeside Village (SMAPI component, Content Patcher, Custom Companions and FTM packs) | 2.5.17 |
| Console Commands and Save Backup (come with SMAPI) | 4.3.2 |
| Switch Tweaks (this project) | 1.0.0 |

### SwitchTweaks

Installed by `make smapi` into `Mods/SwitchTweaks`. It:

- **Streams mod music.** Music and ambient cues that mods add through `Data/AudioChanges` are
  switched to streaming. Otherwise each one is decoded whole into memory at startup, and again
  every time Content Patcher touches that asset. Sound effects are left alone.
- **Precompiles game code** once SMAPI and the mods are loaded, on spare CPU cores, so fewer
  hitches happen in play. The log line `Precompiling done: ...` shows how long it took.
- **CPU boost.** The host turns on the faster CPU mode (`FastLoad`) at launch. SwitchTweaks keeps it
  on until the boot's work is done, then only while a save loads.
- **Moves work onto the black screen** at the start of a day: it loads every NPC's dialogue file
  (otherwise each loads mid-play, about 13 ms apiece) and sets up the game menu once (the
  first menu used to take about 0.7 s to open).
- **Logs hitches.** Every frame slower than `HitchMs` gets a line in SMAPI's log with what the
  main thread did in it: update, draw and the rest; the slowest mod event handlers; timed
  methods; JIT compiling; GC pauses; assets loaded; and SD card file checks. A summary of the
  biggest causes follows after loading a save. Lines start with `hitch`.
- Optionally **spreads the ten-minute update** (`spread_ten_minute.txt`; off by default).

Options, in `Mods/SwitchTweaks/config.json` (created on first run):

| Option | Default | Meaning |
|---|---|---|
| `PrecompileCode` | `true` | Precompile the game's methods after launch. |
| `PrecompileThreads` | `0` | Threads for that; `0` means one per spare core, up to 3. |
| `LogHitches` | `true` | Log slow frames (see above). |
| `HitchMs` | `33` | A frame at least this long (ms) counts as a hitch. |
| `ExtraTimedMethods` | `[]` | More methods to time in the hitch log, as `"Namespace.Type:Method"` (`.ctor` for constructors). |

## Controls

- **Controllers:** Joy-Con (attached or detached) and Pro Controller, as the game's gamepad
  controls. Buttons follow their **labels**: Switch A is the game's A, B is B, and so on. A file
  `buttons.txt` containing `position` switches to the positional (Xbox-style) layout, where
  Switch B is the game's A.
- **Rumble:** the game's vibration is sent to the controllers' motors.
- **Touchscreen as mouse:**
  - Tap: left click.
  - Drag: hold the left button, from where your finger went down.
  - Long press (half a second without moving) or a two-finger tap: right click.
- **USB keyboard and mouse** (through the dock or an adapter): the mouse moves the cursor, with
  both buttons and the scroll wheel. The keyboard works for game keys and text entry, with the
  **US layout**, held keys repeating, and modifier keys.

## Options (files in the app folder)

Create an empty file with one of these names in `sdmc:/switch/stardew/` to change behaviour:

| File | Effect |
|---|---|
| `vanilla.txt` | Start the game without SMAPI or mods. |
| `no_splash.txt` | No loading screen. |
| `static_splash.txt` | A still loading screen instead of the animated one (the animation runs on its own thread and keeps the screen until the game runs smoothly). |
| `buttons.txt` (containing `position`) | Positional controller layout; see [Controls](#controls). |
| `exit_to_home.txt` | When the game quits, end the process and return to HOME instead of hbmenu. |
| `no_map_cache.txt` | Don't use or build the converted-map cache (`cache/maps/`). |
| `managed_png.txt` | Decode mod PNG images with the C# decoder instead of the host's native libpng one. |
| `no_early_serializers.txt` | Make the save serializers on the main thread instead of on spare cores during startup. |
| `gc_default.txt` | Use the runtime's default gen0 GC budget instead of 64 MiB. |
| `gen0_mib.txt` (containing a number) | Use that many MiB as the gen0 GC budget. |
| `spread_ten_minute.txt` | At each in-game ten minutes, update the other locations a few per frame over the next frames instead of all in one frame (as the game does). Off by default: it can make several small stutters in a row. |
| `no_dialogue_preload.txt` | Don't load every NPC's dialogue at the start of each day (normally done on the black screen so it doesn't happen mid-play). |
| `no_menu_warmup.txt` | Don't set up a game menu in the background at the start of the first day (it makes the first menu open faster). |
| `no_file_check_cache.txt` | Ask the SD card every time a content pack checks whether a file exists, instead of remembering. |

## Logs

All logs are plain text on the SD card:

| File | What's in it |
|---|---|
| `sdmc:/switch/stardew/native.log` | The host and runtime. Line 1 is the build time (`host built ...`), so you can tell which `stardew.nro` ran. Then: the cores, CPU boost, loading screen, missing P/Invokes (`PINVOKE MISSING`, `DLSYM MISSING`), input and pad events, the launcher's messages (prefixed `launcher:`), and at the end how the process finished. |
| `sdmc:/switch/stardew/launcher.log` | The launcher's own messages: each assembly loaded, SMAPI start-up, and every unhandled or first-chance exception with its stack. |
| `sdmc:/switch/stardew/home/Library/Application Support/StardewValley/ErrorLogs/SMAPI-latest.txt` | SMAPI's log: mods loaded, errors per mod, boot and save-load timings, SwitchTweaks' `Precompiling done` line and hitch log. |

**Reading a crash.** If the process dies of a CPU fault and the console reports it, native.log
ends with `CRASH:` lines: the fault type, the PC, LR and FAR registers, and a frame-pointer
backtrace. Each address is labelled `host+0x...` (our native code) or `JIT code` (a managed
method). Turn `host+` offsets into functions and source lines with:

```sh
tools/symbolize.sh 0x1234ab 0x2345cd
```

It runs `addr2line` on `host/stardew.elf` inside the `ounce-devkit` image. Use `APP=hello` or
`APP=monogame` for the other apps. The `.elf` must be from the same build as the `.nro` that
crashed.

On retail firmware a crash often isn't reported at all, and the log just stops. The last lines
then show how far it got: compare them with a log from a good run.

## Known issues

- **Timings** (Switch 2, with the [tested mods](#tested-mods): SVE, Ridgeside Village and their
  frameworks, measured on one setup):
  the title screen is ready about 30–40 s after launch, and a save loads in about 28 s. Plain
  game without mods (`vanilla.txt`) is much faster.
- **Stutters that remain:**
  - Warping between locations takes about 0.5–0.9 s with many Content Patcher packs: Content
    Patcher re-checks all of its patches (about 400) on every warp.
  - With Farm Type Manager, the start of each day freezes for several seconds on the black screen
    while it spawns forage, ores and monsters.
  - The ten-minute clock update can cause a short hitch with hundreds of locations.
  - Occasional garbage-collection pauses (gen1, about 0.1–0.4 s).

- **Exit to Desktop doesn't return cleanly.** SMAPI quits through `Environment.Exit` on a
  runtime thread. The host hands that exit to the main thread
  (`host/source/exit_hook.c`), but getting back to hbmenu still crashes or leaves a black
  screen. Close the game from HOME instead. `exit_to_home.txt` is an alternative to try. A
  second start of the game in the same hbmenu session isn't possible: .NET hangs in its first
  GC, so the host shows a message instead.
- **No crash safety yet.** Homebrew on retail firmware gets no CPU exceptions, so a null
  dereference in game or mod code ends the whole process instead of becoming a
  `NullReferenceException` that SMAPI can catch and log. A buggy mod can crash the game.
  Explicit null checks in the JIT were tried and taken out again.
- **Mods compile on first run**, with small hitches the first time things are used (see
  [Mods](#mods)). The game's own code is precompiled after launch by SwitchTweaks.
- **Saved compiled code (ReadyToRun) was tried and reverted.** Precompiling the game's DLLs on the
  Mac with crossgen2 (`--targetos:linux --targetarch:arm64`) and loading them from JIT memory
  crashed while the first precompiled DLL loaded, so that work was taken out. The shipped
  framework's own precompiled code (built for macOS) isn't used either; it's compiled on the fly.
- Steam features (achievements, multiplayer through Steam) don't work; the game reports "Steam
  isn't loaded" and carries on.

## Troubleshooting

- **`docker: image ounce-devkit:latest not found` / builds fail right away.** The images are built
  locally by `make setup`, not pulled from a registry. **`docker system prune -a`, "Clean / Purge
  data" in Docker Desktop, or a Docker reset deletes them**, and every native build, including
  `tools/symbolize.sh`, then fails. Run `make setup` again to rebuild them; it leaves `work/sts2`
  as it is. Avoid purging Docker while you work on this.
- **Docker isn't running / the build hangs at the first `docker run`:** start Docker Desktop and try
  again.
- **`patch does not apply: ...` from `make coreclr`:** the runtime checkout has changes that
  conflict with that patch. Reverse-apply the patch in `work/sts2/work/dotnet-runtime`
  (`git apply --reverse`), remove its line from `.ounce-applied-patches`, and run `make coreclr`
  again.
- **`No Stardew Valley install at: ...`:** pass your install's `Contents/MacOS` folder with
  `GAME=...`; see [Building](#building).
- **`SMAPI is not built: run make smapi-build`:** run `make smapi` (or `make smapi-build` and then
  `make package-smapi`).
- **SMAPI says its deps.json changed and asks to relaunch:** `package-stardew` copies the game's
  `Stardew Valley.deps.json` to `StardewModdingAPI.deps.json`. Copy both to the SD card again.
- **The game runs out of memory or the JIT fails (`STS2 JIT: jitCreate ... failed`):** launch
  hbmenu by holding R on a game, not from the album applet.
- **Black screen or a crash at start-up:** check native.log line 1 to confirm the `.nro` you
  copied is the one you built. Then try `vanilla.txt` to rule out a mod, and look at the end of
  native.log and launcher.log.
- **A mod fails to load:** see SMAPI's log; errors are listed per mod. Remove mods one at a time
  to find a mod that crashes the game.
- **Exit to Desktop leaves a black screen:** see [Known issues](#known-issues); close the game from
  HOME.

## Licences and credits

- This project's own code is MIT (see `LICENSE`).
- [ounce-the-spire-2](https://github.com/asuasu/ounce-the-spire-2), the Switch 2 CoreCLR fork and
  .NET are MIT. libounce is ISC. ounce-devkit, devkitPro and the SDL2/OpenAL Soft portlibs keep
  their own licences.
- [SMAPI](https://github.com/Pathoschild/SMAPI) is LGPL-3.0; we build it from source with our
  patch (`patches/smapi/`, LGPL-3.0 like the code it changes) and don't redistribute it. SMAPI
  bundles Harmony (MIT) and other libraries under their own licences.
- The host links, from the devkit and not part of this repository: libpng (libpng licence),
  zlib (zlib licence), SDL2 (zlib licence), OpenAL Soft (LGPL-2.1), Mesa (MIT) and OunceVK (its own licence). Their
  licences apply to the built `.nro`.
- `tools/make_splash.py` uses Pillow (MIT-CMU) on your Mac; it isn't distributed.
- No Nintendo SDK, keys or firmware are used or included: everything builds with the open
  homebrew toolchain.
- Stardew Valley is by ConcernedApe. You need your own copy, and none of its files are part of
  this project.

Development notes from each stage (the original stage write-ups, findings and the history of the
Exit to Desktop work) are in `docs/DEVELOPMENT-NOTES.md`.
