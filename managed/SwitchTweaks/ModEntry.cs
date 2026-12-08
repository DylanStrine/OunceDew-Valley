// SPDX-License-Identifier: MIT
//
// Switch 2 adjustments, as a mod so they use only SMAPI's public API.
//
// Streamed music: mods add music through Data/AudioChanges. A cue with "StreamedVorbis": false
// is decoded whole into memory whenever the cue list is (re)applied: at startup, and again each
// time Content Patcher changes Data/AudioChanges. Ridgeside Village's 38 tracks (32 MB of Ogg)
// took about 50 s of the boot on the console and a few hundred MB of memory. Music and ambient
// cues are switched to streaming (decoded while playing, as the game does for its own .ogg cues
// that ask for it); short sound effects are left as they are, so they still play instantly.

using System.Diagnostics;
using System.Reflection;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using StardewModdingAPI;
using StardewModdingAPI.Events;
using StardewValley;
using StardewValley.GameData;

namespace SwitchTweaks;

public sealed class ModEntry : Mod
{
    private static readonly HashSet<string> StreamedCategories = new(StringComparer.OrdinalIgnoreCase) { "Music", "Ambient" };

    private sealed class ModConfig
    {
        public bool PrecompileCode { get; set; } = true;

        /// <summary>Threads for precompiling (0: one per spare core, up to 3).</summary>
        public int PrecompileThreads { get; set; }

        /// <summary>With debug_logs.txt: log frames slower than HitchMs, with what the main thread did in them (compiling, GC, assets loaded).</summary>
        public bool LogHitches { get; set; } = true;

        /// <summary>A frame at least this long (ms) counts as a hitch.</summary>
        public int HitchMs { get; set; } = 33;

        /// <summary>More methods to time for the hitch log, besides <see cref="TimedMethods"/> ("Type:Method"; ".ctor" for constructors). Only used with LogHitches.</summary>
        public string[] ExtraTimedMethods { get; set; } = Array.Empty<string>();

        /// <summary>Methods timed for the hitch log (in code, not config.json, so a new build's list is used; nothing called every frame).</summary>
        public static readonly string[] TimedMethods =
        {
            "StardewValley.Game1:performTenMinuteClockUpdate",
            "StardewValley.GameLocation:performTenMinuteUpdate",
            "StardewValley.Game1:onFadeToBlackComplete",
            "StardewValley.Game1:warpFarmer",
            "StardewValley.GameLocation:resetForPlayerEntry",
            "StardewValley.GameLocation:cleanupBeforePlayerExit",
            "StardewValley.NPC:parseMasterSchedule",
            "StardewValley.Pathfinding.PathFindController:findPathForNPCSchedules",
            "StardewValley.NPC:performTenMinuteUpdate",
            "StardewValley.Farm:performTenMinuteUpdate",
            "StardewValley.Menus.GameMenu:.ctor",
            "StardewValley.Menus.ShopMenu:.ctor",
            "StardewValley.Menus.DialogueBox:.ctor",
            "StardewValley.Event:.ctor",
            "ContentPatcher.Framework.ScreenManager:UpdateContext",
            "ContentPatcher.Framework.TokenManager:UpdateContext",
            "ContentPatcher.Framework.PatchManager:UpdateContext",
            "ContentPatcher.Framework.PatchManager:GetPatchesToUpdate",
            "ContentPatcher.Framework.Patches.Patch:UpdateContext",
            "ContentPatcher.Framework.Patches.IncludePatch:UpdateContext",
            "ContentPatcher.Framework.PatchManager:Add",
            "ContentPatcher.Framework.PatchManager:IndexPatch",
            "ContentPatcher.Framework.PatchLoader:LoadPatches",
            "ContentPatcher.Framework.PatchLoader:LoadPatch",
            "ContentPatcher.Framework.PatchLoader:UniquelyNamePatches",
            "ContentPatcher.Framework.PatchLoader:UnloadPatches",
            "ContentPatcher.Framework.ScreenManager:LoadContentPacks",
            "StardewValley.Audio.AudioCueModificationManager:ApplyCueModification",
            "FarmTypeManager.ModEntry+Utility:LoadModConfig",
            "FarmTypeManager.ModEntry+Generation:SpawnTimedSpawns",
            "FarmTypeManager.ModEntry+Utility:GenerateTileList",
            "FarmTypeManager.ModEntry+Utility:SpawnMonster",
            "FarmTypeManager.ModEntry+Utility:SpawnForage",
            "FarmTypeManager.ModEntry+Utility:SpawnLargeObject",
            "FarmTypeManager.ModEntry+Utility:SpawnOre",
            "FarmTypeManager.ModEntry+Utility:LoadFarmData",
            "FarmTypeManager.ModEntry+Utility:ReplaceProtectedSpawns",
            "FarmTypeManager.ModEntry+Generation:ForageGeneration",
            "FarmTypeManager.ModEntry+Generation:LargeObjectGeneration",
            "FarmTypeManager.ModEntry+Generation:OreGeneration",
            "FarmTypeManager.ModEntry+Generation:MonsterGeneration"
        };
    }

    private ModConfig Config = new();

    /// <summary>Detailed logs (hitches, timings, speed checks) are only made with an empty debug_logs.txt in the app folder; the launcher checks the same file.</summary>
    internal static readonly bool DebugLogs = File.Exists("/switch/stardew/debug_logs.txt");

    // CPU boost (faster CPU, slower GPU): the host turns it on at launch. It stays on until a save
    // has been running for 10 s (the first day's start and some mods' first tick are part of the
    // wait), then it's on from going to bed until the next day starts and after leaving the save, or
    // with cpu_boost.txt all the time, except at 4K and 1440p: there the graphics chip is what's slow.
    private bool Boosted = true;
    private volatile bool BootDone;

    /// <summary>With cpu_boost.txt: keep the boost on in a save too.</summary>
    private static readonly bool BoostInSave = File.Exists("/switch/stardew/cpu_boost.txt");

    /// <summary>A test (boost_test.txt with debug_logs.txt): in a save, the boost is on and off for 30 s in turn, to compare the frame rates in the log.</summary>
    private static readonly bool BoostTest = DebugLogs && File.Exists("/switch/stardew/boost_test.txt");

    [DllImport("Switch2Host", EntryPoint = "thread_set_core")]
    private static extern int ThreadSetCore(int core);

    [DllImport("Switch2Host", EntryPoint = "cpu_boost")]
    private static extern int CpuBoost(int on);

    [DllImport("Switch2Host", EntryPoint = "stat_cache_counts")]
    private static extern unsafe void StatCacheCounts(ulong* counts);

    [DllImport("Switch2Host", EntryPoint = "read_ahead_end")]
    private static extern unsafe void ReadAheadEnd(long* results);

    [DllImport("Switch2Host", EntryPoint = "ask_about_mods")]
    private static extern long AskAboutMods();

    private long InSaveSince;
    private bool ReadAheadEnded;

    /// <summary>Loading is over: the host stops reading ahead and writes the list of files for the next start (host/source-mg/stat_cache.c).</summary>
    private void EndReadAhead()
    {
        new Thread(() =>
        {
            try
            {
                long[] r = new long[5];
                unsafe
                {
                    fixed (long* p = r)
                        ReadAheadEnd(p);
                }
                this.Monitor.Log($"Reading ahead: the game got {r[0]} files ({r[1] >> 20} MiB) from memory, got to {r[3]} before they were ready, and {r[2]} weren't needed. List for the next start: {(r[4] >= 0 ? $"{r[4]} lines" : "not written")}.", LogLevel.Trace);
                var timer = Stopwatch.StartNew();
                this.Monitor.Log($"Asked about {AskAboutMods()} more files in the Mods folder in {timer.Elapsed.TotalSeconds:0.0} s, to know them before a mod asks.", LogLevel.Trace);
            }
            catch (Exception ex)
            {
                this.Monitor.Log($"Couldn't end reading ahead: {ex.Message}", LogLevel.Trace);
            }
        }) { IsBackground = true, Name = "SwitchTweaks read-ahead" }.Start();
    }

    private static readonly ulong[] FileCheckBuffer = new ulong[4];
    private static bool NoFileCheckCounts;

    /// <summary>The host's memory of file checks (host/source-mg/stat_cache.c), for the log: checks answered from memory and by the SD card, paths held, and 1 if it's on. Main thread.</summary>
    private static unsafe ulong[] FileCheckCounts()
    {
        if (!NoFileCheckCounts)
        {
            try
            {
                fixed (ulong* p = FileCheckBuffer)
                    StatCacheCounts(p);
            }
            catch (Exception ex) when (ex is EntryPointNotFoundException or DllNotFoundException)
            {
                NoFileCheckCounts = true; // an older stardew.nro
            }
        }
        return FileCheckBuffer;
    }

    private static string FileCheckSummary()
    {
        ulong[] counts = FileCheckCounts();
        return NoFileCheckCounts ? "" : $"File checks under Mods and Content: {counts[0]} remembered, {counts[1]} on the SD card, {counts[2]} paths held{(counts[3] == 0 ? ", remembering is OFF" : "")}. ";
    }

    [DllImport("Switch2Host", EntryPoint = "core_mask")]
    private static extern long CoreMask();

    [DllImport("Switch2Host", EntryPoint = "threads_spread")]
    private static extern int ThreadsSpread();

    [DllImport("Switch2Host", EntryPoint = "uptime_ms")]
    private static extern long HostUptimeMs();

    // Hitch logger state (main thread only).
    private readonly Stopwatch FrameClock = new();
    private TimeSpan LastJitTime;
    private long LastJitCount;
    private int LastGc0, LastGc1, LastGc2;
    private readonly List<StardewModdingAPI.Framework.SwitchAssetTiming.Entry> AssetsThisFrame = new();
    private double HitchAssetMs, HitchReadMs;
    // Asset loads while a save loads (all threads): total time and SD read time.
    private double LoadAssetMs, LoadReadMs;
    private long LoadReadBytes;
    private int LoadAssets;
    private int HitchesLogged;
    private const int HitchLogLimit = 600;
    private int HitchCount;
    private double HitchMsTotal, HitchJitMsTotal;
    private int HitchesWithJit, HitchesWithGc, HitchesWithAssets;
    private bool TitleSeen;
    private volatile bool SpreadTenMinute;
    private bool MenuWarmed;
    private long LastAsked, LastRemembered;
    private long LastFileQueries, LastFileQueryTicks, LastFileCached;
    // Frame phases (main thread): the last update (UpdateTicking to UpdateTicked) and the draws
    // since, and the GC pause time so far (GC.GetTotalPauseDuration, .NET 7+, read by reflection).
    private long UpdateStart, DrawStart;
    private double LastUpdateMs, DrawMs;
    private TimeSpan LastGcPause;
    private static readonly Func<TimeSpan>? GcPause = typeof(GC).GetMethod("GetTotalPauseDuration", BindingFlags.Public | BindingFlags.Static) is { } pause ? pause.CreateDelegate<Func<TimeSpan>>() : null;
    // Hitch time by timed method and by mod handler, over the session.
    private readonly Dictionary<string, (double ms, int hitches)> HitchCauses = new();
    private Stopwatch? SaveLoadTimer;

    /// <summary>Seconds since the host started, as the host, launcher and SMAPI log them.</summary>
    private static string BootStamp(bool mainThread = true)
    {
        string at;
        try
        {
            at = $"{HostUptimeMs() / 1000.0:0.000} s";
        }
        catch
        {
            at = "?";
        }
        if (!mainThread)
            return $"boot {at}";
        return $"boot {at} | main-thread JIT {System.Runtime.JitInfo.GetCompilationTime(currentThread: true).TotalSeconds:0.0} s, {System.Runtime.JitInfo.GetCompiledMethodCount(currentThread: true)} methods | GC {GC.CollectionCount(0)}/{GC.CollectionCount(1)}/{GC.CollectionCount(2)}";
    }

    public override void Entry(IModHelper helper)
    {
        this.Config = helper.ReadConfig<ModConfig>();
        bool logHitches = this.Config.LogHitches && DebugLogs;
        helper.Events.Content.AssetRequested += this.OnAssetRequested;
        Memory.Install(helper, this.Monitor);
        try { XnbFiles.Install(new HarmonyLib.Harmony("SwitchTweaks.XnbFiles"), this.Monitor); }
        catch (Exception ex) { this.Monitor.Log($"MonoGame unpacks .xnb files itself: {ex.Message}", LogLevel.Trace); }
        try { MapProperties.Install(new HarmonyLib.Harmony("SwitchTweaks.MapProperties"), this.Monitor); }
        catch (Exception ex) { this.Monitor.Log($"xTile reads map properties itself: {ex.Message}", LogLevel.Trace); }
        if (Profiler.Enabled)
            Profiler.Begin(this.Monitor);
        if (File.Exists("/switch/stardew/tiered.txt"))
            this.Monitor.Log("TIMING TEST: tiered.txt is in /switch/stardew, so tiered compilation is ON. This is for measuring only, not for normal play: delete tiered.txt afterwards.", LogLevel.Warn);
        if (logHitches)
        {
            StardewModdingAPI.Framework.SwitchFrameTiming.SetMainThread();
            MethodTimer.SetMainThread();
            helper.Events.GameLoop.UpdateTicking += this.OnUpdateTickingForHitches;
            helper.Events.GameLoop.UpdateTicked += (_, _) => this.LastUpdateMs = (Stopwatch.GetTimestamp() - this.UpdateStart) * 1000.0 / Stopwatch.Frequency;
            helper.Events.Display.Rendering += (_, _) => this.DrawStart = Stopwatch.GetTimestamp();
            helper.Events.Display.Rendered += (_, _) =>
            {
                this.DrawMs += (Stopwatch.GetTimestamp() - this.DrawStart) * 1000.0 / Stopwatch.Frequency;
                FrameStats.AddDraw(Game1.graphics.GraphicsDevice.Metrics);
            };
            helper.Events.Specialized.LoadStageChanged += (_, e) =>
            {
                var stage = e.NewStage;
                if (stage is StardewModdingAPI.Enums.LoadStage.None or StardewModdingAPI.Enums.LoadStage.ReturningToTitle)
                    this.SaveLoadTimer = null;
                else if (this.SaveLoadTimer == null)
                    this.SaveLoadTimer = Stopwatch.StartNew();
                this.Monitor.Log($"[{BootStamp()}] load stage {e.NewStage}{(this.SaveLoadTimer != null ? $" ({this.SaveLoadTimer.Elapsed.TotalSeconds:0.0} s into the load)" : "")}", LogLevel.Trace);
            };
            helper.Events.GameLoop.SaveLoaded += (_, _) =>
            {
                this.Monitor.Log($"[{BootStamp()}] save loaded{(this.SaveLoadTimer != null ? $" in {this.SaveLoadTimer.Elapsed.TotalSeconds:0.0} s" : "")}: {this.LoadAssets} asset loads took {this.LoadAssetMs / 1000:0.0} s (SD reads {this.LoadReadMs / 1000:0.0} s for {this.LoadReadBytes >> 20} MiB; the rest is decoding, mod edits and texture upload). {MapCacheSummary()} {this.HitchSummary()}", LogLevel.Info);
                this.SaveLoadTimer = null;
                this.LoadAssets = 0;
                this.LoadAssetMs = this.LoadReadMs = 0;
                this.LoadReadBytes = 0;
            };
            helper.Events.GameLoop.ReturnedToTitle += (_, _) =>
            {
                this.SaveLoadTimer = null;
                this.Monitor.Log($"[{BootStamp()}] back at the title. {this.HitchSummary()}", LogLevel.Info);
            };
        }
        // Stutter fixes and method timing are Harmony patches, which cost about 3 s on the main
        // thread when made in Entry. They're made on a spare thread once the game has launched,
        // while Content Patcher's long first frame keeps the game busy; none of the patched
        // methods run at the title.
        helper.Events.GameLoop.GameLaunched += (_, _) =>
        {
            try { DrawTracking.Install(new HarmonyLib.Harmony("SwitchTweaks.DrawTracking"), helper, this.Monitor); }
            catch (Exception ex) { this.Monitor.Log($"Couldn't set up the Content Patcher Animations change: {ex}", LogLevel.Trace); }
            try { OggLengths.Install(new HarmonyLib.Harmony("SwitchTweaks.OggLengths"), this.Monitor); }
            catch (Exception ex) { this.Monitor.Log($"Couldn't set up quick music lengths: {ex}", LogLevel.Trace); }
            try { SkipIntro.Install(new HarmonyLib.Harmony("SwitchTweaks.SkipIntro"), helper, this.Monitor); }
            catch (Exception ex) { this.Monitor.Log($"Couldn't set up new saves without the intro: {ex}", LogLevel.Warn); }
            if (logHitches)
            {
                // these do run at the title, so patch them here, while the main thread can't be in them
                try { MethodTimer.Install("SwitchTweaks.FrameStats", FrameStats.Methods, this.Monitor); }
                catch (Exception ex) { this.Monitor.Log($"Couldn't set up frame timing: {ex}", LogLevel.Trace); }
            }
            new Thread(() =>
            {
                var timer = Stopwatch.StartNew();
                var harmony = new HarmonyLib.Harmony("SwitchTweaks");
                if (File.Exists("/switch/stardew/spread_ten_minute.txt"))
                {
                    try { this.SpreadTenMinute = TenMinuteSpreader.Install(harmony, this.Monitor); }
                    catch (Exception ex) { this.Monitor.Log($"Couldn't set up spreading the ten-minute update: {ex}", LogLevel.Trace); }
                }
                try { NpcMapUpdates.Install(harmony, this.Monitor); }
                catch (Exception ex) { this.Monitor.Log($"Couldn't set up the NPC Map Locations change: {ex}", LogLevel.Trace); }
                try { NpcPaths.Install(harmony, this.Monitor); }
                catch (Exception ex) { this.Monitor.Log($"Couldn't set up the faster NPC paths: {ex}", LogLevel.Trace); }
                try { SpawnTiles.Install(harmony, this.Monitor); }
                catch (Exception ex) { this.Monitor.Log($"Couldn't set up the Farm Type Manager change: {ex}", LogLevel.Trace); }
                try { MachineTiles.Install(harmony, this.Monitor); }
                catch (Exception ex) { this.Monitor.Log($"Couldn't set up the Automate change: {ex}", LogLevel.Trace); }
                try { DisplayModes.Install(harmony, this.Monitor); }
                catch (Exception ex) { this.Monitor.Log($"Couldn't set up 4K mode: {ex}", LogLevel.Warn); }
                if (logHitches)
                {
                    try { MethodTimer.Install("SwitchTweaks.MethodTimer", ModConfig.TimedMethods.Concat(this.Config.ExtraTimedMethods).Distinct(), this.Monitor); }
                    catch (Exception ex) { this.Monitor.Log($"Couldn't set up method timing: {ex}", LogLevel.Trace); }
                }
                this.Monitor.Log($"[{BootStamp(false)}] patches made in {timer.Elapsed.TotalSeconds:0.0} s on a spare thread.", LogLevel.Trace);
            }) { IsBackground = true, Name = "SwitchTweaks patches" }.Start();
        };
        helper.Events.GameLoop.UpdateTicked += (_, _) =>
        {
            if (this.SpreadTenMinute)
                TenMinuteSpreader.OnUpdateTicked();
            NpcMapUpdates.OnUpdateTicked(this.Monitor);
            DisplayModes.OnUpdateTicked();
        };
        helper.Events.GameLoop.DayEnding += (_, _) => TenMinuteSpreader.FlushAll();
        helper.Events.GameLoop.Saving += (_, _) => TenMinuteSpreader.FlushAll();
        helper.Events.GameLoop.ReturnedToTitle += (_, _) => TenMinuteSpreader.FlushAll();
        // The first game menu took about 0.7 s to open (setting up its pages the first time); make
        // and drop one while the screen is still black at the start of the first day instead.
        helper.Events.GameLoop.SaveLoaded += (_, _) => this.MenuWarmed = false;
        // Each NPC loads its dialogue file (about 13 ms each on the console) the first time the
        // game asks for it, often during a ten-minute update mid-play. Load them all here instead,
        // while the screen is still black at the start of the day.
        helper.Events.GameLoop.DayStarted += (_, _) =>
        {
            if (File.Exists("/switch/stardew/no_dialogue_preload.txt"))
                return;
            var timer = Stopwatch.StartNew();
            int npcs = 0, failed = 0;
            foreach (GameLocation location in Game1.locations)
            {
                foreach (NPC npc in location.characters)
                {
                    if (npc is StardewValley.Monsters.Monster || !npc.IsVillager)
                        continue;
                    try { _ = npc.Dialogue; npcs++; }
                    catch { failed++; }
                }
            }
            this.Monitor.Log($"NPC dialogue loaded for {npcs} NPCs in {timer.ElapsedMilliseconds} ms{(failed > 0 ? $" ({failed} failed)" : "")}.", LogLevel.Trace);
        };
        helper.Events.GameLoop.DayStarted += (_, _) =>
        {
            if (this.MenuWarmed || File.Exists("/switch/stardew/no_menu_warmup.txt") || StardewValley.Game1.activeClickableMenu != null)
                return;
            this.MenuWarmed = true;
            var timer = Stopwatch.StartNew();
            try
            {
                _ = new StardewValley.Menus.GameMenu(false);
                this.Monitor.Log($"Game menu warmed up in {timer.ElapsedMilliseconds} ms.", LogLevel.Trace);
            }
            catch (Exception ex)
            {
                this.Monitor.Log($"Game menu warm-up failed after {timer.ElapsedMilliseconds} ms: {ex.Message}", LogLevel.Trace);
            }
        };
        helper.Events.GameLoop.GameLaunched += (_, _) =>
        {
            this.Monitor.Log($"[{BootStamp()}] game launched (all mods ready)", LogLevel.Trace);
            if (DebugLogs)
                SpeedCheck.Run(this.Monitor, "before precompiling");
            if (this.Config.PrecompileCode)
                new Thread(() => { this.Precompile(); this.BootDone = true; }) { IsBackground = true, Name = "SwitchTweaks precompile", Priority = ThreadPriority.Lowest }.Start();
            else
                this.BootDone = true;
        };
        helper.Events.GameLoop.UpdateTicked += this.OnUpdateTicked;
        // all mods have had GameLaunched by the first tick
        helper.Events.GameLoop.UpdateTicking += this.OnFirstTick;
    }

    private void OnFirstTick(object? sender, UpdateTickingEventArgs e)
    {
        this.Helper.Events.GameLoop.UpdateTicking -= this.OnFirstTick;
        try { EarlySerializers.Start(this.Monitor); }
        catch (Exception ex) { this.Monitor.Log($"Couldn't make the save serializers early: {ex}", LogLevel.Trace); }
    }

    /// <summary>Mod assemblies a precompiling thread got stuck on, one name per line (left out from the next start on).</summary>
    private string SkipFile => Path.Combine(this.Helper.DirectoryPath, "precompile-skip.txt");

    private void Precompile()
    {
        // the game first, then the mods (loaded from memory, so no file location)
        string[] gameAssemblies = { "Stardew Valley", "StardewValley.GameData", "MonoGame.Framework", "xTile" };
        var assemblies = AppDomain.CurrentDomain.GetAssemblies();
        var order = gameAssemblies
            .Select(name => assemblies.FirstOrDefault(a => a.GetName().Name == name))
            .Where(a => a != null)
            .Concat(assemblies.Where(a => !a.IsDynamic && (string.IsNullOrEmpty(a.Location) || a.Location.Contains("/Mods/")) && a.GetName().Name != "Microsoft.GeneratedCode"))
            .Distinct()
            .ToArray();

        // Leave out mods that use types this game version doesn't have, and mods a worker got stuck
        // on in an earlier run. Their code is compiled when it's first used, as without precompiling.
        var skipped = PrecompileSkips.Find(order!, gameAssemblies, this.SkipFile);
        if (skipped.Count > 0)
            this.Monitor.Log($"Not precompiling {skipped.Count} of {order.Length} assemblies: {string.Join("; ", skipped.Select(p => $"{p.Key} ({p.Value})"))}", LogLevel.Trace);
        order = order.Where(a => !skipped.ContainsKey(a!.GetName().Name ?? "")).ToArray();

        var timer = Stopwatch.StartNew();
        var methods = new List<MethodBase>();
        foreach (Assembly assembly in order!)
        {
            foreach (Type type in GetTypes(assembly!))
            {
                if (type.ContainsGenericParameters)
                    continue;
                try
                {
                    const BindingFlags all = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static | BindingFlags.DeclaredOnly;
                    foreach (MethodBase method in type.GetMethods(all).Cast<MethodBase>().Concat(type.GetConstructors(all)))
                    {
                        if (method.IsAbstract || method.ContainsGenericParameters || (method.MethodImplementationFlags & (MethodImplAttributes.InternalCall | MethodImplAttributes.Runtime | MethodImplAttributes.Native)) != 0 || (method.Attributes & MethodAttributes.PinvokeImpl) != 0)
                            continue;
                        methods.Add(method);
                    }
                }
                catch
                {
                    // skip the type
                }
            }
        }
        // Menu and UI code first (the game's StardewValley.Menus and BellsAndWhistles, and any mod
        // namespace with Menus, UI or Gui in it), so the first menu opened is ready soonest; the
        // rest keeps its order.
        static bool IsUi(MethodBase method)
        {
            string ns = method.DeclaringType?.Namespace ?? "";
            return ns.Contains(".Menus") || ns.Contains("BellsAndWhistles") || ns.Contains(".UI") || ns.EndsWith("UI") || ns.Contains("Gui") || ns.Contains(".Menu");
        }
        methods = methods.Where(IsUi).Concat(methods.Where(m => !IsUi(m))).ToList();
        int uiCount = methods.Count(IsUi);
        double listed = timer.Elapsed.TotalSeconds;

        // Several threads, each on a core of its own: the highest cores the process has, away
        // from the game's main thread.
        List<int> cores = new();
        try
        {
            long mask = CoreMask();
            for (int core = 63; core >= 0; core--)
                if ((mask & (1L << core)) != 0)
                    cores.Add(core);
        }
        catch (Exception ex)
        {
            this.Monitor.Log($"Couldn't read the core mask: {ex.Message}", LogLevel.Trace);
        }
        int threads = this.Config.PrecompileThreads > 0 ? this.Config.PrecompileThreads : Math.Clamp(cores.Count - 3, 1, 3);
        int next = 0, compiled = 0, failed = 0;
        var workers = new Thread[threads];
        var current = new MethodBase?[threads]; // what each worker is on, for the log if one gets stuck
        for (int i = 0; i < threads; i++)
        {
            int? core = i < cores.Count ? cores[i] : null;
            int worker = i;
            workers[i] = new Thread(() =>
            {
                if (core.HasValue)
                {
                    try
                    {
                        ThreadSetCore(core.Value);
                    }
                    catch
                    {
                        // stay where it is
                    }
                }
                for (int index; (index = Interlocked.Increment(ref next) - 1) < methods.Count;)
                {
                    if (index == uiCount)
                        this.Monitor.Log($"[{BootStamp(false)}] menu and UI code ({uiCount} methods) handed out after {timer.Elapsed.TotalSeconds:0.0} s; now the rest.", LogLevel.Trace);
                    Volatile.Write(ref current[worker], methods[index]);
                    try
                    {
                        RuntimeHelpers.PrepareMethod(methods[index].MethodHandle);
                        Interlocked.Increment(ref compiled);
                    }
                    catch
                    {
                        Interlocked.Increment(ref failed);
                    }
                }
                Volatile.Write(ref current[worker], null);
            })
            { IsBackground = true, Name = $"SwitchTweaks precompile {i + 1}", Priority = ThreadPriority.Lowest };
            workers[i].Start();
        }
        // With a big mod pack a worker got stuck for good on one method, which kept the CPU boost
        // (and so a slower GPU) on. If nothing has moved for 20 s, log where they are and go on.
        int lastDone = -1;
        long lastMove = Stopwatch.GetTimestamp();
        while (workers.Any(w => w.IsAlive))
        {
            Thread.Sleep(100);
            int done = Volatile.Read(ref compiled) + Volatile.Read(ref failed);
            if (done != lastDone)
            {
                lastDone = done;
                lastMove = Stopwatch.GetTimestamp();
            }
            else if (Stopwatch.GetTimestamp() - lastMove >= 20 * Stopwatch.Frequency)
            {
                string stuck = string.Join(", ", Enumerable.Range(0, threads).Select(i => Volatile.Read(ref current[i])).Where(m => m != null)
                    .Select(m => $"{m!.DeclaringType?.FullName}:{m.Name} ({m.DeclaringType?.Assembly.GetName().Name})"));
                this.Monitor.Log($"[{BootStamp(false)}] precompiling is stuck at {done} of {methods.Count} methods; carrying on without it. Stuck on: {stuck}", LogLevel.Warn);
                PrecompileSkips.Remember(this.SkipFile, Enumerable.Range(0, threads).Select(i => Volatile.Read(ref current[i])?.DeclaringType?.Assembly.GetName().Name), gameAssemblies);
                return;
            }
        }

        string spread = "";
        try
        {
            spread = $"; {ThreadsSpread()} runtime threads spread over the cores";
        }
        catch
        {
            // older host
        }
        this.Monitor.Log($"[{BootStamp(false)}] precompiling finished", LogLevel.Trace);
        this.Monitor.Log($"Precompiling done: {compiled} methods of {order.Length} assemblies in {timer.Elapsed.TotalSeconds:0.0} s (listing {listed:0.0} s) on {threads} thread(s), cores {string.Join(",", cores.Take(threads))} ({failed} couldn't be compiled){spread}.", LogLevel.Info);
    }

    // Hitch logger: the time from one update to the next is one frame (update and draw). A frame at
    // least HitchMs long is logged with what the main thread did in it: methods compiled (JIT) and
    // how long that took, garbage collections, assets loaded, and the open menu. Frames while a save
    // loads and before the title screen are left out (they are long by design).
    private void OnUpdateTickingForHitches(object? sender, UpdateTickingEventArgs e)
    {
        TimeSpan jit = System.Runtime.JitInfo.GetCompilationTime(currentThread: true);
        long jitCount = System.Runtime.JitInfo.GetCompiledMethodCount(currentThread: true);
        int gc0 = GC.CollectionCount(0), gc1 = GC.CollectionCount(1), gc2 = GC.CollectionCount(2);
        TimeSpan gcPause = GcPause?.Invoke() ?? TimeSpan.Zero;
        var handlers = StardewModdingAPI.Framework.SwitchFrameTiming.Take();
        var timed = MethodTimer.Take();
        ulong[] fileChecks = FileCheckCounts();
        long remembered = (long)fileChecks[0], asked = (long)fileChecks[1];
        long fileQueries = StardewModdingAPI.Framework.SwitchFileChecks.Queries, fileQueryTicks = StardewModdingAPI.Framework.SwitchFileChecks.QueryTicks, fileCached = StardewModdingAPI.Framework.SwitchFileChecks.Cached;

        if (!this.TitleSeen && StardewValley.Game1.activeClickableMenu is StardewValley.Menus.TitleMenu)
        {
            this.TitleSeen = true;
            this.Monitor.Log($"[{BootStamp()}] title screen", LogLevel.Info);
        }

        if (this.FrameClock.IsRunning)
        {
            double ms = this.FrameClock.Elapsed.TotalMilliseconds;
            bool loading = StardewValley.Game1.gameMode == StardewValley.Game1.loadingMode || this.SaveLoadTimer != null;
            if (loading || !StardewModdingAPI.Context.IsWorldReady)
                FrameStats.Reset();
            else
                FrameStats.AddFrame(ms, this.LastUpdateMs, this.DrawMs, handlers.totalMs, timed, this.Boosted, this.Monitor);
            if (ms >= this.Config.HitchMs && this.TitleSeen && !loading)
            {
                double jitMs = (jit - this.LastJitTime).TotalMilliseconds;
                long methods = jitCount - this.LastJitCount;
                string gc = gc2 > this.LastGc2 ? "gen2" : gc1 > this.LastGc1 ? "gen1" : gc0 > this.LastGc0 ? "gen0" : "";
                this.HitchCount++;
                this.HitchMsTotal += ms;
                this.HitchJitMsTotal += jitMs;
                if (methods > 0) this.HitchesWithJit++;
                if (gc != "") this.HitchesWithGc++;
                void AddCause(string cause, double causeMs)
                {
                    if (causeMs < 1) return;
                    this.HitchCauses.TryGetValue(cause, out var entry);
                    this.HitchCauses[cause] = (entry.ms + causeMs, entry.hitches + 1);
                }
                foreach (var t in timed.Where(t => !FrameStats.IsPart(t.name)))
                    AddCause(t.name, t.ms);
                if (handlers.topName != null)
                    AddCause("handler " + handlers.topName, handlers.topMs);
                AddCause("draw (whole)", this.DrawMs);
                AddCause("GC pauses", (gcPause - this.LastGcPause).TotalMilliseconds);
                AddCause("JIT", jitMs);
                double assetMs = this.AssetsThisFrame.Where(a => a.OnMainThread).Sum(a => a.TotalMs);
                double readMs = this.AssetsThisFrame.Where(a => a.OnMainThread).Sum(a => a.ReadMs);
                long readBytes = this.AssetsThisFrame.Where(a => a.OnMainThread).Sum(a => a.ReadBytes);
                if (this.AssetsThisFrame.Count > 0) this.HitchesWithAssets++;
                this.HitchAssetMs += assetMs;
                this.HitchReadMs += readMs;

                if (this.HitchesLogged < HitchLogLimit)
                {
                    this.HitchesLogged++;
                    string menu = StardewValley.Game1.activeClickableMenu?.GetType().Name ?? (StardewModdingAPI.Context.IsWorldReady ? "world" : "none");
                    double pauseMs = (gcPause - this.LastGcPause).TotalMilliseconds;
                    double other = ms - this.LastUpdateMs - this.DrawMs;
                    this.Monitor.Log(
                        $"hitch {ms:0} ms: update {this.LastUpdateMs:0} ms, draw {this.DrawMs:0} ms, other {Math.Max(0, other):0} ms" +
                        (handlers.totalMs >= 1 ? $"; mod handlers {handlers.totalMs:0} ms (slowest: {handlers.topName} {handlers.topMs:0} ms)" : "") +
                        (timed.Count > 0 ? "; timed: " + string.Join(", ", timed.Where(t => t.ms >= 1).Take(ms >= 5000 ? 20 : 10).Select(t => $"{t.name} {t.ms:0} ms" + (t.calls > 1 ? $" ({t.calls}x)" : ""))) : "") +
                        (fileQueries + fileCached > this.LastFileQueries + this.LastFileCached
                            ? $"; file checks: {fileQueries - this.LastFileQueries} on the SD card ({(fileQueryTicks - this.LastFileQueryTicks) * 1000.0 / Stopwatch.Frequency:0} ms), {fileCached - this.LastFileCached} remembered"
                            : "") +
                        (asked + remembered > this.LastAsked + this.LastRemembered
                            ? $"; stat: {asked - this.LastAsked} on the SD card, {remembered - this.LastRemembered} remembered"
                            : "") +
                        $"; JIT {jitMs:0} ms ({methods} methods)" +
                        (gc != "" ? $", GC {gc} (pause {pauseMs:0} ms)" : "") +
                        (this.AssetsThisFrame.Count > 0
                            ? $", {this.AssetsThisFrame.Count} asset loads {assetMs:0} ms (SD read {readMs:0} ms, {readBytes / 1024} KiB; decoding/edits/upload {assetMs - readMs:0} ms): " +
                              string.Join(", ", this.AssetsThisFrame.OrderByDescending(a => a.TotalMs).Take(6).Select(a => $"{a.Name} {a.TotalMs:0}/{a.ReadMs:0} ms")) +
                              (this.AssetsThisFrame.Count > 6 ? ", ..." : "")
                            : "") +
                        $" | menu {menu}" + (this.BootDone ? "" : " | precompiling still running"),
                        LogLevel.Trace);
                    if (this.HitchesLogged == HitchLogLimit)
                        this.Monitor.Log($"hitch log limit ({HitchLogLimit}) reached; only the totals are kept from here on.", LogLevel.Trace);
                }
            }
        }

        // asset loads finished since the last update (from our SMAPI's timing)
        this.AssetsThisFrame.Clear();
        while (StardewModdingAPI.Framework.SwitchAssetTiming.Recent.TryDequeue(out var entry))
        {
            if (this.SaveLoadTimer != null)
            {
                this.LoadAssets++;
                this.LoadAssetMs += entry.TotalMs;
                this.LoadReadMs += entry.ReadMs;
                this.LoadReadBytes += entry.ReadBytes;
            }
            this.AssetsThisFrame.Add(entry);
        }
        this.LastJitTime = jit;
        this.LastJitCount = jitCount;
        this.LastGc0 = gc0;
        this.LastGc1 = gc1;
        this.LastGc2 = gc2;
        this.LastGcPause = gcPause;
        this.LastFileQueries = fileQueries;
        this.LastFileQueryTicks = fileQueryTicks;
        this.LastAsked = asked;
        this.LastRemembered = remembered;
        this.LastFileCached = fileCached;
        this.DrawMs = 0;
        this.LastUpdateMs = 0;
        this.FrameClock.Restart();
        this.UpdateStart = Stopwatch.GetTimestamp();
    }

    private static string MapCacheSummary()
    {
        try
        {
            Type? cache = typeof(StardewModdingAPI.Framework.SwitchAssetTiming).Assembly.GetType("StardewModdingAPI.Framework.ContentManagers.SwitchMapCache");
            if (cache == null)
                return "";
            object? Get(string name) => cache.GetField(name, BindingFlags.Public | BindingFlags.Static)?.GetValue(null);
            string summary = $"Map cache: {Get("Hits")} from cache ({Convert.ToDouble(Get("HitMs")) / 1000:0.0} s), {Get("Conversions")} converted ({Convert.ToDouble(Get("ConvertMs")) / 1000:0.0} s), {Get("Skipped")} not cacheable.";

            // mod images: how many, how long, and how many the host's native decoder did
            Assembly smapi = cache.Assembly;
            Type? png = smapi.GetType("StardewModdingAPI.Framework.ContentManagers.SwitchPngDecoder");
            Type? mod = smapi.GetType("StardewModdingAPI.Framework.ContentManagers.ModContentManager");
            object? decoded = mod?.GetField("ImagesDecoded", BindingFlags.NonPublic | BindingFlags.Static)?.GetValue(null);
            object? ticks = mod?.GetField("ImageDecodeTicks", BindingFlags.NonPublic | BindingFlags.Static)?.GetValue(null);
            if (decoded != null && ticks != null)
            {
                summary += $" Mod images since boot: {decoded} decoded in {Convert.ToDouble(ticks) / System.Diagnostics.Stopwatch.Frequency:0.0} s";
                if (png != null)
                    summary += $" ({png.GetField("NativeCount")?.GetValue(null)} native, {png.GetField("FallbackCount")?.GetValue(null)} fell back to managed)";
                summary += ".";
            }
            return summary;
        }
        catch
        {
            return "";
        }
    }

    private string HitchSummary()
    {
        if (this.HitchCount == 0)
            return "Hitches so far: none.";
        string causes = this.HitchCauses.Count == 0 ? "" : " Biggest causes in hitches: " + string.Join(", ", this.HitchCauses.OrderByDescending(p => p.Value.ms).Take(10).Select(p => $"{p.Key} {p.Value.ms / 1000:0.0} s in {p.Value.hitches}")) + ".";
        return $"Hitches so far: {this.HitchCount} ({this.HitchMsTotal / 1000:0.0} s in all), {this.HitchesWithJit} with compiling (JIT {this.HitchJitMsTotal / 1000:0.0} s of it), {this.HitchesWithGc} with a GC, {this.HitchesWithAssets} with assets loading (assets {this.HitchAssetMs / 1000:0.0} s, of which SD reads {this.HitchReadMs / 1000:0.0} s). SD reads since boot: {StardewModdingAPI.Framework.SwitchAssetTiming.Ms(StardewModdingAPI.Framework.SwitchAssetTiming.ReadTicks) / 1000:0.0} s for {StardewModdingAPI.Framework.SwitchAssetTiming.ReadBytes >> 20} MiB in {StardewModdingAPI.Framework.SwitchAssetTiming.ReadFiles} files. Content pack file checks: {StardewModdingAPI.Framework.SwitchFileChecks.Queries} on the SD card ({StardewModdingAPI.Framework.SwitchFileChecks.QueryTicks * 1000.0 / Stopwatch.Frequency / 1000:0.0} s), {StardewModdingAPI.Framework.SwitchFileChecks.Cached} remembered. {FileCheckSummary()}{TenMinuteSpreader.Summary()}{causes}";
    }

    // (Holding off full GCs during save loads with GCLatencyMode.LowLatency was tried and removed:
    // on the console it made the GC collect thousands of times during a load and then end the
    // process with a fatal GC error, 0x80131506.)

    private void OnUpdateTicked(object? sender, UpdateTickedEventArgs e)
    {
        TitleMusic.OnUpdateTicked(this.Monitor);
        if (DebugLogs)
            SkipIntroLog.OnUpdateTicked(this.Monitor);
        if (DebugLogs && !StardewModdingAPI.Context.IsWorldReady)
            SpeedCheck.RunIfDue(this.Monitor, this.BootDone ? "title, precompiling over" : "title, precompiling");
        bool inSave = StardewModdingAPI.Context.IsWorldReady;
        if (!inSave)
            this.InSaveSince = 0;
        else if (this.InSaveSince == 0)
            this.InSaveSince = Environment.TickCount64;
        long inSaveMs = inSave ? Environment.TickCount64 - this.InSaveSince : 0;
        if (!this.ReadAheadEnded && inSaveMs > 30000)
        {
            this.ReadAheadEnded = true;
            this.EndReadAhead();
        }
        bool want = !this.BootDone || inSaveMs < 10000 || StardewValley.Game1.newDay;
        if (BoostTest && !want && StardewModdingAPI.Context.IsWorldReady)
            want = Environment.TickCount64 / 30000 % 2 == 0;
        else if (BoostInSave && StardewModdingAPI.Context.IsWorldReady && !DisplayModes.BigScreen)
            want = true;
        if (want == this.Boosted)
            return;
        this.Boosted = want;
        try
        {
            CpuBoost(want ? 1 : 0);
            FrameStats.Reset(); // so a line in the log is all one or the other
            this.Monitor.Log(want ? "CPU boost on." : "CPU boost off.", LogLevel.Trace);
        }
        catch (Exception ex)
        {
            this.Monitor.Log($"Couldn't change the CPU boost: {ex.Message}", LogLevel.Trace);
        }
    }

    private static IEnumerable<Type> GetTypes(Assembly assembly)
    {
        try
        {
            return assembly.GetTypes();
        }
        catch (ReflectionTypeLoadException ex)
        {
            return ex.Types.Where(t => t != null)!;
        }
    }

    private void OnAssetRequested(object? sender, AssetRequestedEventArgs e)
    {
        if (!e.NameWithoutLocale.IsEquivalentTo("Data/AudioChanges"))
            return;

        // after every other mod's edits
        e.Edit(asset =>
        {
            var cues = asset.AsDictionary<string, AudioCueData>().Data;
            int changed = 0;
            foreach (AudioCueData cue in cues.Values)
            {
                if (cue.StreamedVorbis || cue.Category is null || !StreamedCategories.Contains(cue.Category))
                    continue;
                if (cue.FilePaths is null || cue.FilePaths.Count == 0 || !cue.FilePaths.All(p => p.EndsWith(".ogg", StringComparison.OrdinalIgnoreCase)))
                    continue;
                cue.StreamedVorbis = true;
                changed++;
            }
            if (changed > 0)
                this.Monitor.Log($"Streaming {changed} music/ambient cues instead of decoding them at load.", LogLevel.Trace);
        }, AssetEditPriority.Late + 1000);
    }
}
