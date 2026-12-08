# Technical details

The README covers building, installing and playing. This file has the rest: how the pieces fit, our patches, SwitchTweaks' internals, the loading screen and icon, tuning switches, reading crashes, and timings.

## How it fits together

| Piece | Where it comes from | What it does |
|---|---|---|
| CoreCLR 9.0.7 for Switch 2 | `asuasu/dotnet-runtime-ounce` (via ounce-the-spire-2), plus our `patches/*.patch` | The .NET runtime and JIT, built as a static library. |
| .NET 9.0.7 base class library | Microsoft's `Microsoft.NETCore.App.Runtime.osx-arm64` 9.0.7 package from nuget.org | The managed framework DLLs in `runtime/` on the SD card. |
| Native host | `host/` | The `.nro`. It starts CoreCLR, provides SDL2, OpenAL, GL and input, answers the P/Invokes the game and MonoGame make, shows a loading screen, and logs to SD. |
| Launcher | `managed/StardewLauncher` | Sets up paths and starts SMAPI, or the plain game. |
| SmapiSwitch | `managed/SmapiSwitch` | Makes Harmony (MonoMod) work on .NET 9 and with kaiHEN's code memory, and keeps the compiler from building patched methods into their callers (a patch would do nothing there). It also has a virtual method nobody has called yet compiled before it is patched, which .NET 9 otherwise skips; the patch would land in a stub that normal calls never use. |
| SwitchTweaks | `managed/SwitchTweaks` (a SMAPI mod) | Console-specific adjustments; see [Mods](#mods). |
| SMAPI 4.5.2 | Built from source (`work/smapi`, tag 4.5.2) with `patches/smapi/switch2.patch` | The mod loader. |
| MonoGame | The game's own `MonoGame.Framework.dll` (3.8.0.1641) | The game's framework. The stage-2 test app uses the same version from NuGet. |
| Stardew Valley | **Your** macOS install | Copied into `dist/` by `make package-stardew`; never part of this repo. |

The host's source is in `host/source` (runtime start-up, logging, exit and thread handling, CPU
boost) and `host/source-mg` (SDL/MonoGame glue, touch/keyboard/mouse input, rumble, loading
screen, game-specific native stubs).

## Runtime and SMAPI patches

`make coreclr` applies every `patches/*.patch` to the runtime checkout once, in name order, and
records them in `work/sts2/work/dotnet-runtime/.ounce-applied-patches`. Details are in
`patches/README.md`.

| Patch | What it fixes |
|---|---|
| `coreclr-accept-x64-il-assemblies.patch` | The macOS game's own DLLs are IL-only but marked x64 (it runs under Rosetta there). The binder and loader accept them on arm64. |
| `coreclr-hostcodeheap-kaihen-staging.patch` | On kaiHEN, writes to code memory go to a staging copy and appear only when published. The code heap for DynamicMethods (which Harmony uses) read its free list back too early, so the first DynamicMethod threw OutOfMemoryException. |
| `coreclr-rwblock-exact-release.patch` | Several threads compiling at once could release another writer's mapping ("The RW block to unmap was not found"). Each writer now releases exactly its own block. |
| `coreclr-interleaved-backout-kaihen.patch` | Two threads creating DynamicMethods for the same module at once: the loser's backout wrote straight into read-only code memory and the process died silently. It now writes through the staging copy. |
| `patches/smapi/switch2.patch` | SMAPI: uses rooted paths for the game folder (the runtime reports `sdmc:/...`). Decodes mod PNGs with the host's native libpng (there is no native SkiaSharp on the console), falling back to MonoGame's managed decoder. Keeps a cache of mod maps converted from `.tmx` to `.tbin` in `cache/maps/`. Keeps the mod DLLs it has checked and rewritten in `cache/mods/` (`SwitchModCache.cs`), and reads the Mods folder on a spare core while the game is created (`SwitchModScan.cs`). Remembers which files content packs have asked about, instead of asking the SD card each time, and the asset names it has parsed. Skips locations where nothing changed when it looks for changes each tick. Writes its log on a thread of its own. Doesn't rewrite a JSON file that already has the same text. Makes a map tile's property dictionary only when it's used (`SwitchTileMemory.cs`: 56 bytes a tile instead of 136). Adds timing for the boot, assets, event handlers and frames, used by SwitchTweaks' hitch log. |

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
- **Release zip** (`tools/package-release.sh`): it has the default icon. At the start,
  `host/source-mg/first_start.c` makes an icon from the player's own `App.icns`, if it's in
  `/switch/stardew/`, and puts it in `stardew.nro`. It also moves the game's files the app
  needs out of `/switch/stardew/Contents/` (players copy that whole folder from their install),
  deletes the rest of it, which is only for Macs, and says on screen if any of the game's files are
  missing. To keep the icon you
  built with, don't copy `Contents` or `App.icns` to the console.
- **Loading screen:** at start-up the host reads four of the game's own files from the SD card
  (`dist/` has them after `make package-stardew`) with a small XNB/LZX reader
  (`host/source-mg/xnb.c`):
  - the water tile from `Content/Maps/summer_beach.xnb` (the 16x16 tile at x 144, y 0), which
    fills the screen. It drifts up and slightly left, with an old-console scanline wobble, and
    neighbouring columns are staggered so the grid isn't obvious. It sits over a blue gradient
    fixed to the screen;
  - a few things lying in the water (rocks, pebbles, a bottle, specks) from
    `Content/Maps/spring_outdoorsTileSheet.xnb` (16x16 at x 352 y 1072, x 384 y 1056,
    x 384 y 960, x 368 y 1072), scattered sparingly under the ripples and tinted by the gradient;
  - the font of the status text from `Content/Fonts/SpriteFont1.xnb`, the one in the game's menus;
  - the progress bar from `Content/LooseSprites/Cursors.xnb`: the game's energy bar on its side.

  The status text and the bouncing dots are drawn on top. native.log says where the tile and
  sprites came from (`splash: water tile from summer_beach.xnb ...`). If those files can't be
  read, the screen falls back to the plain background, the texts in `splash_data.h` and a plain bar.

Under the text is a progress bar (`host/source-mg/boot_progress.c`). SMAPI reports each mod as it
loads and starts, and the host counts the files Content Patcher reads after that. How long each part
took is kept in `cache/loading-times.txt`, so from the second start on the bar moves evenly with your
set of mods. native.log has the times too (`splash: loading took ...`).

The waves you hear are the beach's own sound (the `ocean` cue), also read from your copy of the
game: `host/source-mg/xact.c` finds it through `Content/XACT/Sound Bank.xsb` and reads only that
sound (1.3 MB) from `Wave Bank.xwb`. `splash_sound.c` loops it on a thread of its own and fades
it out once the game has the screen. Until the game opens its sound, the waves have an audio
output of their own; that one is closed first, and from then on they're mixed into the game's
output. native.log shows both, and when the game itself was first audible (`mg: the game's ...`).
`no_splash_sound.txt` turns the waves off.

### Changing the loading screen

`tools/make_splash.py` makes `host/source-mg/splash_data.h` (plain status texts, a background,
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

## Thread data without a lock

`host/source/fast_tls.c` finds the runtime's data for the current thread without a lock. The runtime needs
it whenever an object is made. The port's own version calls `pthread_once`, which here takes one lock for the
whole process each time, so threads compiling code held up the main thread while mods loaded.

## Memory for big blocks

`host/source-mg/big_alloc.c` hands out blocks of 4 MiB and up: the .NET heap's segments and the
graphics driver's 16 MiB pieces. libounce's malloc can fit only one such piece in each 32 MiB of
heap, so with a big mod pack the driver ran out (wrong textures) with 1.5 GiB still free. Lines in
`native.log` that start with `memory:` show what is in use; `REFUSED` means it really ran out.

It sets aside 6.75 GiB in one piece when the first of them is needed, with the GC's segments at one end and the rest at
the other. Many smaller pieces, as before, were left with gaps that nothing fitted in after a few hours, about 1 GiB
in all, and the game then stopped for a second twice a minute while the GC looked for room.

The same file stops the runtime from setting aside 1 GiB for compiled code when it starts, which this
port doesn't use (compiled code goes into kaiHEN's own memory). That leaves the GC more room for new
segments; when it was refused them, the game froze for about 3 seconds every few seconds.

It also makes the GC's segments really come back. The port's `munmap` ignored them (the GC returns them in
two parts), so each one the GC was done with was lost, and after a night or two there was no room left to
save. `memory: freed` lines in `native.log` show segments coming back.

## Reading ahead

Loading reads thousands of small files, and opening each one on the SD card takes time. With SMAPI,
`host/source-mg/stat_cache.c` writes the order in which files are checked and read, until 30 s into the
first save, to `cache/read-order.txt`. On the next start a spare thread reads them in that order just ahead of the
game (at most 96 MiB waiting, files up to 16 MiB). The first start after installing only makes the list.
SMAPI's log has a line starting with `Reading ahead:` that says how much it helped.

After that, the thread asks the SD card about the other files in the `Mods` folder, so that Content Patcher's checks for
files it uses for the first time, often on the way into an area, are answered from memory.

## Starting faster from the second time

These keep something from one start for the next, so the first start after installing or updating isn't faster:

- **Checked mod DLLs** (`cache/mods/`). SMAPI goes through every instruction of every mod DLL and rewrites what the current
  game needs. The result is kept for as long as the mod, the mods loaded before it, the game and SMAPI stay the same. Changing
  a mod has SMAPI check it, and the mods loaded after it, once. SMAPI's log has a line starting with `Mod cache:`.

## SwitchTweaks

Installed by `make smapi` into `Mods/SwitchTweaks`. It:

- **Leaves outdated mods out of precompiling.** Mods that use game types this version doesn't have,
  and mods precompiling got stuck on before (`Mods/SwitchTweaks/precompile-skip.txt`), are compiled
  as they run instead.
- **Title music after unmuting.** The game drops a track it reaches while muted; the title screen's
  track is asked for again once the volume is up.
- **Streams mod music.** Music and ambient cues that mods add through `Data/AudioChanges` are
  switched to streaming. Otherwise each one is decoded whole into memory at startup, and again
  every time Content Patcher touches that asset. Sound effects are left alone.
- **Precompiles game code** once SMAPI and the mods are loaded, on spare CPU cores, so fewer
  hitches happen in play. The log line `Precompiling done: ...` shows how long it took.
- **CPU boost.** The host turns on the faster CPU mode (`FastLoad`) at launch. SwitchTweaks keeps it
  on until a save has been running for 10 s, then from going to bed until the next day starts (with
  `cpu_boost.txt`, while playing too).
- **Compacts memory.** The GC spreads the game's objects over more and more memory and gives none back, so a
  long session ran out. When memory gets short, they're moved together when you go to bed or at the start of the
  day, which takes a few seconds (`Memory.cs`; log lines start with `Memory compacted`). If the GC was already
  refused memory, it's done right away.
- **Makes SpaceCore's save serializers early**, on spare cores during startup (`EarlySerializers.cs`). Opening the
  list of saves used to freeze for about 8 s while they were made.
- **Gets music lengths from the files' last page** (`OggLengths.cs`) instead of going through every music file mods add.
- **New saves with "Skip intro"** (`SkipIntro.cs`). The game makes the world inside the click on OK, before it or the
  player has a location, which a mod may not expect. They now get the temporary location that the intro gives them,
  and a loading message is shown instead of a frozen character screen. Log lines start with `Skip intro`.
- **Moves work onto the black screen** at the start of a day: it loads every NPC's dialogue file
  (otherwise each loads mid-play, about 13 ms apiece) and sets up the game menu once (the
  first menu used to take about 0.7 s to open).
- **Logs hitches**, with `debug_logs.txt` (see the README). Every frame slower than `HitchMs` gets a line in SMAPI's log with what the
  main thread did in it: update, draw and the rest; the slowest mod event handlers; timed
  methods; JIT compiling; GC pauses; assets loaded; and SD card file checks. A summary of the
  biggest causes follows after loading a save. Lines start with `hitch`. Every 10 s in a save, a line
  starting with `frames:` has the frame rate, the average time of each part of a frame and how much
  is drawn. With an empty `boost_test.txt` as well, the CPU boost goes on and off every 30 s in a save,
  to compare the two.
- **Profiler**, with empty `debug_logs.txt` and `profile.txt` files: the host looks at the main thread 400
  times a second (`host/source-mg/profiler.c`), and every 20 s SMAPI's log gets a `profile:` report of the
  game, mod and driver code it was in. Native addresses are offsets in `host/stardew.elf` from the same
  build. Every minute in a save, a `profile of the pauses` has what was going on inside the short freezes (changing
  areas, the ten-minute update, the start of the day). The log gets long and the game a little slower, so only for tests.
- **NPC Map Locations** works out where every NPC is twice a second, even with no map showing (about
  17 ms each time with a big mod pack). In single-player it's now only done while the map page is open,
  and every 2 s for that mod's minimap.
- **Content Patcher Animations** notes each sprite drawn, to know which textures to animate, and parses the
  texture's asset name each time (about a fifth of the main thread's time on a busy farm). Each texture is
  now noted in one picture out of 8; the mod only asks whether it was drawn in the last 5 seconds.
- **NPCs' daily paths** (`NpcPaths.cs`). Each night the game works out where every NPC walks the next day. The same
  search, with each tile's checks made once and plain arrays instead of objects, finds the same paths faster.
- **Farm Type Manager** reads the kinds of ground of a whole map for each spawn area, at the start of each day. While
  it spawns, each map is now only read once (`SpawnTiles.cs`). It also takes each tile it tried out of the front of a
  long list, which moved all the others up; now nothing moves, and the same places are picked (`SpawnPlaces.cs`).
- **Automate** looks for machines on every tile of every location at the start of the day. Tiles with nothing on them,
  nearly all, are now passed over before it sets up its search (`MachineTiles.cs`). Only for Automate 2.6.1, the
  version this was checked against, and not if another mod adds kinds of machines to it.
- **Map properties** (`MapProperties.cs`). A map has the same few tile property names and values thousands of times;
  they're now read into one string each instead of a new one every time.
- **The game's `.xnb` files** are unpacked by the host (`host/source-mg/lzx.c`, `XnbFiles.cs`) instead of by MonoGame's
  C# decoder. The results are the same for all 3541 packed files of the game, about 3 times faster on a Mac. If the host
  doesn't take a file, MonoGame's own decoder gets it.
- Optionally **spreads the ten-minute update** (`spread_ten_minute.txt`; off by default).

Options, in `Mods/SwitchTweaks/config.json` (created on first run):

| Option | Default | Meaning |
|---|---|---|
| `PrecompileCode` | `true` | Precompile the game's methods after launch. |
| `PrecompileThreads` | `0` | Threads for that; `0` means one per spare core, up to 3. |
| `LogHitches` | `true` | Log slow frames (see above). Only with `debug_logs.txt`. |
| `HitchMs` | `33` | A frame at least this long (ms) counts as a hitch. |
| `ExtraTimedMethods` | `[]` | More methods to time in the hitch log, as `"Namespace.Type:Method"` (`.ctor` for constructors). |

## Tuning and diagnostic switches

Empty files in `sdmc:/switch/stardew/`, besides the ones in the README:

| File | Effect |
|---|---|
| `no_splash.txt` | No loading screen. |
| `static_splash.txt` | A still loading screen instead of the animated one. |
| `no_map_cache.txt` | Don't use or build the converted-map cache (`cache/maps/`). |
| `no_mod_cache.txt` | Have SMAPI check and rewrite every mod DLL at each start (don't use `cache/mods/`). |
| `no_early_mod_scan.txt` | Read the Mods folder after the game is created, as SMAPI does. |
| `no_ogg_lengths.txt` | Let the game go through each music file for its length. |
| `managed_xnb.txt` | Unpack the game's `.xnb` files with MonoGame's C# decoder instead of the host's. |
| `managed_png.txt` | Decode mod PNG images with the C# decoder instead of the host's native libpng one. |
| `no_early_serializers.txt` | Make the save serializers on the main thread instead of on spare cores during startup. |
| `no_read_ahead.txt` | Don't read files ahead while loading. |
| `no_compact.txt` | Never compact memory. |
| `no_tile_memory.txt` | Give every map tile its own property dictionary, as the game does. |
| `gc_default.txt` | Use the runtime's default gen0 GC budget instead of 64 MiB. |
| `gen0_mib.txt` (containing a number) | Use that many MiB as the gen0 GC budget. |
| `spread_ten_minute.txt` | At each in-game ten minutes, update the other locations a few per frame instead of all in one frame. Off by default: it can make several small stutters in a row. |
| `no_dialogue_preload.txt` | Don't load every NPC's dialogue at the start of each day. |
| `no_menu_warmup.txt` | Don't set up a game menu in the background at the start of the first day. |
| `no_fast_paths.txt` | Use the game's own search for the NPCs' daily paths. |
| `no_machine_tiles.txt` | Leave Automate's search for machines as it is. |
| `no_map_properties.txt` | Let xTile read map properties itself. |
| `no_spawn_tiles.txt` | Leave Farm Type Manager's spawning as it is. |
| `no_file_check_cache.txt` | Ask the SD card every time something checks whether a file under `Mods` or `Content` exists, instead of remembering (`host/source-mg/stat_cache.c` and SMAPI's `HasFile`). |

## Display modes

The display switches in the README (`4k.txt`, `hz120.txt`, `novrr.txt`) use libounce's
window API:

- **4K docked:** the host (`host/source-mg/mg_sdl.c`) creates the window at the TV's default
  resolution (`appletGetDefaultDisplayResolution`) when docked, and reports that size to the
  game, including through `SDL_GetDesktopDisplayMode`/`SDL_GetCurrentDisplayMode`. In handheld
  mode it stays at 1920x1080. When the operation mode changes, it resizes the window and
  sends the game a window-size event. Switch Tweaks (`DisplayModes.cs`) then has the game
  apply the new back-buffer size, and scales `Game1.zoomModifier` by the screen height / 1080 in
  `Game1.SetWindowSize`, so the zoom and UI scale options mean the same at 4K as at 1080p.
  Switch Tweaks also puts `1920 x 1080` and `3840 x 2160 (docked)` in the game's Resolution option, which
  switches right away and makes or deletes `4k.txt`.
  The game draws the world and the menus into two pictures of its own size (1920x1080 at 100% zoom) and stretches
  them over the screen, so Switch Tweaks has those two made at their size on the screen, and the host scales the GL
  viewport and scissor rectangle while they're drawn into (`host/source-mg/hires.c`). That needs the game's
  borderless mode, so it's put back in that mode while 4K is chosen.
  Without Switch Tweaks (or with `vanilla.txt`) the switch is ignored. Stardew's own art is pixel art, so 4K gives it
  sharp edges but no new detail; big textures from mods do show more. It's four times the pixels per frame.
  `2560 x 1440 (docked)` (`1440` in `4k.txt`) keeps the screen at 4K but makes those two pictures 1440 lines high. The
  CPU boost slows the graphics chip, so while playing at either size it's off, also with `cpu_boost.txt`. With
  `debug_logs.txt`, `mg: graphics:` lines in `native.log` say how long the graphics chip takes for a picture, and how
  fast the CPU runs.
- **120 Hz:** `nwindowSetFrameRates(120, 60, vrr)` asks VI2 for 120 Hz. The game's logic and
  drawing run at a fixed 60 per second (MonoGame's fixed time step), so it still makes 60
  frames; at 120 Hz each one waits at most about 8 ms for the screen instead of about 17 ms.
  It's applied again after the game sets its vsync, since a swap interval withdraws it.
- **VRR:** libounce requests VRR for the window by default; VI2 uses it where the system
  allows and the display supports it (the handheld screen). `novrr.txt` declines it
  (`nwindowSetVrr(false)`).

native.log shows the result: `mg: display options: ...` at start, `mg: display now 60 Hz, VRR
active (handheld)` whenever the refresh rate or VRR state changes, and `mg: docked: screen ...`
when 4K mode resizes the screen.

## Prebuilt runtime

Compiling the Switch 2 CoreCLR needs its 2 GB source and a long compile, so build.py downloads
a prebuilt copy instead (about 12 MB, from this repository's GitHub Releases). It holds only
the CoreCLR static libraries (debug info stripped), one generated header, the CoreCLR fork's
`src/native` headers and the .NET licence files: no game files. The libraries include two
files compiled from ounce-the-spire-2 (`runtime/switch2/coreclr_compat.c` and
`coreclr_doublemapping.cpp`); that repository is used under its own terms and, at the time of
writing, has no LICENSE file. `prebuilt.txt` lists its
runtime ID, SHA-256 and URL. The download is used only when its SHA-256 matches and its ID is
this checkout's (`python3 tools/prebuilt.py id`), a hash of the pinned commits in
`tools/setup.sh` and the runtime patches in `patches/`. When those change, build.py builds
from source until a new archive is made. `--from-source` always builds it.

To make a new archive after changing a runtime patch:

1. Build the runtime from source: `python3 build.py --from-source` (or `make coreclr`).
2. `python3 tools/prebuilt.py pack`. It checks the runtime was built from exactly the pinned
   commits and every patch, then writes `work/prebuilt/coreclr-switch2-<id>.tar.gz` and updates
   `prebuilt.txt`.
3. On GitHub, create a release tagged `runtime-<id>` and attach that archive (the URL in
   `prebuilt.txt` must work), then commit `prebuilt.txt`.

With the prebuilt runtime, crash addresses inside CoreCLR still resolve to function names,
but not to source lines; build with `--from-source` to get those.

## Reading a crash

If the process dies of a CPU fault and the console reports it, native.log
ends with `CRASH:` lines: the fault type, the PC, LR and FAR registers, and a frame-pointer
backtrace. Each address is labelled `host+0x...` (our native code) or `JIT code` (a managed
method). Turn `host+` offsets into functions and source lines with:

```sh
tools/symbolize.sh 0x1234ab 0x2345cd
```

It runs `addr2line` on `host/stardew.elf` inside the `ounce-devkit` image. Use The `.elf` must be from the same build as the `.nro` that
crashed.

On retail firmware a crash often isn't reported at all, and the log just stops. The last lines
then show how far it got: compare them with a log from a good run.

## Timings and remaining stutters

Measured on one setup with the tested mods (SVE, Ridgeside Village and their frameworks): the
title screen is ready about 30–40 s after launch, and a save loads in about 28 s. The plain game
without mods is much faster.

- Warping between locations takes about 0.5–0.9 s with many Content Patcher packs: Content
  Patcher re-checks all of its patches (about 400) on every warp.
- With Farm Type Manager, the start of each day freezes for several seconds on the black screen
  while it spawns forage, ores and monsters.
- The ten-minute clock update can cause a short hitch with hundreds of locations.
- Occasional garbage-collection pauses (gen1, about 0.1–0.4 s).
- Saved compiled code (ReadyToRun) was tried and reverted: precompiling the game's DLLs with
  crossgen2 crashed while the first precompiled DLL loaded.
