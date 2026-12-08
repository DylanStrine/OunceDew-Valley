// SPDX-License-Identifier: MIT
//
// StardewLauncher: the managed entry point of the stardew host (host/ with APP=stardew).
//
// The host calls Program.Run ([UnmanagedCallersOnly]) on its runtime thread. This sets up what
// the game expects from a desktop process, then calls the game's own entry point,
// StardewValley.Program.Main, from "Stardew Valley.dll" in the app folder:
//   - working directory and HOME: /switch/stardew and /switch/stardew/home, so the game's
//     settings, saves and error logs (~/.config/StardewValley) stay on the SD card;
//   - launcher.log: this launcher's messages, every unhandled exception, and the first
//     exceptions thrown anywhere (first-chance, with stack), to find what stops the game.

using System.Reflection;
using System.Runtime.InteropServices;

namespace StardewLauncher;

public static class Program
{
    const string Dir = "/switch/stardew";
    static StreamWriter? _log;
    static readonly System.Diagnostics.Stopwatch Clock = System.Diagnostics.Stopwatch.StartNew();
    static int _firstChance;
    const int FirstChanceLimit = 300;
    const int FirstChanceDetailed = 30;

    /// <summary>Every 5 s: compile (JIT) time and count, GC pauses, memory, exceptions, so slow boots
    /// can be split into compiling, garbage collection and the rest.</summary>
    static void StartStats()
    {
        var thread = new Thread(() =>
        {
            TimeSpan lastJit = TimeSpan.Zero, lastGc = TimeSpan.Zero;
            double lastAt = 0;
            long lastAllocated = 0;
            int lastGen0 = 0;
            while (true)
            {
                Thread.Sleep(5000);
                double at = Clock.Elapsed.TotalSeconds;
                TimeSpan jit = System.Runtime.JitInfo.GetCompilationTime();
                TimeSpan gc = GC.GetTotalPauseDuration();
                Log($"stats {DateTime.UtcNow:HH:mm:ss}: last {at - lastAt:0.0}s spent {(jit - lastJit).TotalSeconds:0.0}s compiling, {(gc - lastGc).TotalSeconds:0.0}s in GC | " +
                    $"total: compile {jit.TotalSeconds:0.0}s ({System.Runtime.JitInfo.GetCompiledMethodCount()} methods, {System.Runtime.JitInfo.GetCompiledILBytes() / 1024} KiB IL), " +
                    $"GC {gc.TotalSeconds:0.0}s ({GC.CollectionCount(0)}/{GC.CollectionCount(1)}/{GC.CollectionCount(2)}), heap {GC.GetTotalMemory(false) >> 20} MiB, " +
                    $"allocated {GC.GetTotalAllocatedBytes() >> 20} MiB, exceptions {_firstChance} | {ProcessMemory()}" +
                    (GC.CollectionCount(0) > lastGen0 ? $", {(GC.GetTotalAllocatedBytes() - lastAllocated) / (GC.CollectionCount(0) - lastGen0) >> 20} MiB allocated per gen0 GC" : ""));
                lastJit = jit; lastGc = gc; lastAt = at;
                lastAllocated = GC.GetTotalAllocatedBytes(); lastGen0 = GC.CollectionCount(0);
            }
        }) { IsBackground = true, Name = "launcher stats" };
        thread.Start();
    }

    [DllImport("Switch2Host", EntryPoint = "uptime_ms")]
    static extern long HostUptimeMs();

    [DllImport("Switch2Host", EntryPoint = "memory_total")]
    static extern long HostMemoryTotal();

    [DllImport("Switch2Host", EntryPoint = "memory_used")]
    static extern long HostMemoryUsed();

    static string ProcessMemory()
    {
        try { return $"process memory {HostMemoryUsed() >> 20}/{HostMemoryTotal() >> 20} MiB"; }
        catch { return "process memory ?"; }
    }

    /// <summary>The GC's view of memory and its settings, once at start.</summary>
    static void LogGcSetup()
    {
        try
        {
            GCMemoryInfo info = GC.GetGCMemoryInfo();
            Log($"GC: total available {info.TotalAvailableMemoryBytes >> 20} MiB, high memory load at {info.HighMemoryLoadThresholdBytes >> 20} MiB, " +
                $"server {System.Runtime.GCSettings.IsServerGC}, latency {System.Runtime.GCSettings.LatencyMode}; {ProcessMemory()}");
            var config = GC.GetConfigurationVariables();
            Log("GC configuration: " + string.Join(", ", config.Select(p => $"{p.Key}={p.Value}")));
        }
        catch (Exception e)
        {
            Log("GC setup: " + e.Message);
        }
    }

    /// <summary>A boot stage on the host's clock (seconds since the host started), with the main
    /// thread's compile time so far: "[boot 12.345 s | main-thread JIT 8.1 s, 4512 methods] stage".</summary>
    static void BootMark(string stage)
    {
        string at;
        try { at = $"{HostUptimeMs() / 1000.0:0.000} s"; }
        catch { at = "?"; }
        Log($"[boot {at} | main-thread JIT {System.Runtime.JitInfo.GetCompilationTime(currentThread: true).TotalSeconds:0.0} s, " +
            $"{System.Runtime.JitInfo.GetCompiledMethodCount(currentThread: true)} methods | GC {GC.CollectionCount(0)}/{GC.CollectionCount(1)}/{GC.CollectionCount(2)}] {stage}");
    }

    static void Log(string message)
    {
        string line = $"[{Clock.Elapsed.TotalSeconds,8:0.000}] {message}";
        try
        {
            Console.Error.WriteLine("launcher: " + line);
            lock (Clock) _log?.WriteLine(line);
        }
        catch { }
    }

    // First run: the game's own default is "windowed borderless", which it starts in a 1280x720
    // window; start in fullscreen at the screen's 1920x1080 instead. Only when the game has no
    // startup_preferences yet: settings the player chose are left alone.
    static void WriteDefaultStartupPreferences()
    {
        string folder = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "StardewValley");
        string path = Path.Combine(folder, "startup_preferences");
        if (File.Exists(path)) return;
        Directory.CreateDirectory(folder);
        File.WriteAllText(path,
            "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n" +
            "<StartupPreferences xmlns:xsi=\"http://www.w3.org/2001/XMLSchema-instance\" xmlns:xsd=\"http://www.w3.org/2001/XMLSchema\">\n" +
            "  <windowMode>2</windowMode>\n" +
            "  <fullscreenResolutionX>1920</fullscreenResolutionX>\n" +
            "  <fullscreenResolutionY>1080</fullscreenResolutionY>\n" +
            "  <languageCode>en</languageCode>\n" +
            "</StartupPreferences>\n");
        Log("wrote default startup_preferences (fullscreen 1920x1080, English) to " + path);
    }

    // The save serializers (SaveGame's static XmlSerializers) generate code for the whole save
    // format, about 6 s on the main thread while the game is created. Run SaveGame's static
    // constructor on a spare core now, while the launcher and SMAPI start up: the runtime makes
    // the main thread wait for it if it gets there first, so nothing sees half-made serializers.
    // A second thread makes the Options and StartupPreferences serializers (the runtime's
    // XmlSerializer cache then hands the game the same ones). no_early_serializers.txt turns it off.
    static void StartSerializerWarmup()
    {
        if (File.Exists(Path.Combine(Dir, "no_early_serializers.txt")))
        {
            Log("no_early_serializers.txt found: the save serializers are made on the main thread.");
            return;
        }

        void Start(string name, Action work)
        {
            var thread = new Thread(() =>
            {
                long start = System.Diagnostics.Stopwatch.GetTimestamp();
                try
                {
                    work();
                    Log($"early serializers ({name}) ready in {System.Diagnostics.Stopwatch.GetElapsedTime(start).TotalSeconds:0.00} s");
                }
                catch (Exception e)
                {
                    Log($"early serializers ({name}) failed after {System.Diagnostics.Stopwatch.GetElapsedTime(start).TotalSeconds:0.00} s: {e}");
                }
            }, 4 * 1024 * 1024) { IsBackground = true, Name = "early serializers: " + name };
            thread.Start();
        }

        Start("save", () =>
        {
            Assembly game = Assembly.Load("Stardew Valley");
            Type saveGame = game.GetType("StardewValley.SaveGame", throwOnError: true)!;
            System.Runtime.CompilerServices.RuntimeHelpers.RunClassConstructor(saveGame.TypeHandle);
        });
        Start("options", () =>
        {
            Assembly game = Assembly.Load("Stardew Valley");
            foreach (string typeName in new[] { "StardewValley.StartupPreferences", "StardewValley.Options" })
                _ = new System.Xml.Serialization.XmlSerializer(game.GetType(typeName, throwOnError: true)!);
        });
        Log("making the save serializers on spare cores");
    }

    [UnmanagedCallersOnly]
    public static int Run()
    {
        try
        {
            _log = new StreamWriter(Path.Combine(Dir, "launcher.log"), append: false) { AutoFlush = true };
            Log($"StardewLauncher on .NET {Environment.Version}, {RuntimeInformation.OSDescription}, {Environment.ProcessorCount} CPUs");
            BootMark("launcher started");
            LogGcSetup();
            // Test switch: xml_reflection.txt makes the game's XmlSerializers work by reflection
            // instead of generating code. Generating it (the save serializers, set up while the
            // game is created) took about 6 s of the boot.
            if (File.Exists(Path.Combine(Dir, "xml_reflection.txt")))
            {
                try
                {
                    var mode = typeof(System.Xml.Serialization.XmlSerializer).GetProperty("Mode", BindingFlags.NonPublic | BindingFlags.Static)!;
                    mode.SetValue(null, Enum.ToObject(mode.PropertyType, 1)); // SerializationMode.ReflectionOnly
                    Log("TEST: xml_reflection.txt found: XmlSerializer set to reflection only (no generated code).");
                }
                catch (Exception e)
                {
                    Log("xml_reflection.txt: couldn't set XmlSerializer's mode: " + e.Message);
                }
            }
            if (File.Exists(Path.Combine(Dir, "tiered.txt")))
                Log("TIMING TEST: tiered.txt found, tiered compilation is ON. Not for normal play; delete tiered.txt afterwards.");

            // The host's native thread enters .NET through [UnmanagedCallersOnly], and the runtime
            // marks such threads as background threads. Stardew takes "not a background thread" to
            // mean "the main thread" (Game1.IsOnMainThread), and on any other thread it skips UI
            // mode: menus were laid out for a 0x0 UI viewport and drawn without their render target
            // (shifted title screen, misplaced menu clicks). This is the game's main thread.
            Thread.CurrentThread.IsBackground = false;
            Log($"game thread {Environment.CurrentManagedThreadId}, background {Thread.CurrentThread.IsBackground}");

            string home = Path.Combine(Dir, "home");
            Directory.CreateDirectory(home);
            Environment.SetEnvironmentVariable("HOME", home);
            Environment.SetEnvironmentVariable("XDG_CONFIG_HOME", Path.Combine(home, ".config"));
            Environment.SetEnvironmentVariable("XDG_DATA_HOME", Path.Combine(home, ".local", "share"));
            Environment.CurrentDirectory = Dir;
            Log($"HOME {home}, AppData {Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData)}, base {AppContext.BaseDirectory}");

            try { WriteDefaultStartupPreferences(); }
            catch (Exception e) { Log("could not write default startup_preferences: " + e.Message); }

            AppDomain.CurrentDomain.UnhandledException += (_, e) => Log("UNHANDLED: " + e.ExceptionObject);
            // Every exception, caught or not, with a stack trace for the first few (a stack trace is
            // slow to make here, so later ones get a one-line note; the total is in the stats).
            // Detailed logs: only with an empty debug_logs.txt in the app folder (SwitchTweaks
            // checks the same file).
            bool debugLogs = File.Exists(Path.Combine(Dir, "debug_logs.txt"));
            Log(debugLogs ? "debug_logs.txt found: detailed logs on" : "detailed logs off (an empty debug_logs.txt in " + Dir + " turns them on)");
            if (debugLogs) AppDomain.CurrentDomain.FirstChanceException += (_, e) =>
            {
                int n = Interlocked.Increment(ref _firstChance);
                if (n <= FirstChanceDetailed)
                    Log($"first-chance #{n}: {e.Exception.GetType().FullName}: {e.Exception.Message}\n{Environment.StackTrace}");
                else if (n <= FirstChanceLimit)
                    Log($"first-chance #{n}: {e.Exception.GetType().FullName}: {e.Exception.Message}");
                else if (n == FirstChanceLimit + 1)
                    Log("first-chance: limit reached, not logging more");
            };
            if (debugLogs) StartStats();
            if (debugLogs) AppDomain.CurrentDomain.AssemblyLoad += (_, e) => Log($"loaded {e.LoadedAssembly.GetName().Name} {e.LoadedAssembly.GetName().Version}");

            if (!File.Exists(Path.Combine(Dir, "Stardew Valley.dll")) || !Directory.Exists(Path.Combine(Dir, "Content")))
            {
                Log("Stardew Valley.dll or Content/ is missing from " + Dir + ": copy the game files (tools/package-stardew.sh).");
                return 2;
            }

            // The host lists only the runtime and this launcher as trusted platform assemblies (so
            // their Location isn't "sdmc:/..."). The game's assemblies, SMAPI and its smapi-internal
            // libraries are loaded here, from "/switch/stardew/...", by file name.
            System.Runtime.Loader.AssemblyLoadContext.Default.Resolving += (context, name) =>
            {
                foreach (string folder in new[] { Dir, Path.Combine(Dir, "smapi-internal") })
                {
                    string path = Path.Combine(folder, name.Name + ".dll");
                    if (!File.Exists(path)) continue;
                    var loaded = context.LoadFromAssemblyPath(path);
                    Log($"resolving {name.Name} from {path} (Location {loaded.Location})");
                    return loaded;
                }
                return null;
            };

            StartSerializerWarmup();

            // SMAPI mode: StardewModdingAPI.dll in the app folder, and no vanilla.txt (the host
            // makes the same choice, to turn tiered compilation off for Harmony).
            string smapiPath = Path.Combine(Dir, "StardewModdingAPI.dll");
            bool smapi = File.Exists(smapiPath) && !File.Exists(Path.Combine(Dir, "vanilla.txt"));
            if (smapi)
            {
                Log("SMAPI mode (put an empty vanilla.txt in " + Dir + " to start the game without it)");
                // SMAPI wants a copy of this game file under its own name, and otherwise makes it and exits
                string deps = Path.Combine(Dir, "Stardew Valley.deps.json"), smapiDeps = Path.Combine(Dir, "StardewModdingAPI.deps.json");
                if (File.Exists(deps) && (!File.Exists(smapiDeps) || !File.ReadAllBytes(deps).AsSpan().SequenceEqual(File.ReadAllBytes(smapiDeps))))
                    File.Copy(deps, smapiDeps, overwrite: true);
                string helper = Path.Combine(Dir, "smapi-internal", "SmapiSwitch.dll");
                var detours = System.Runtime.Loader.AssemblyLoadContext.Default.LoadFromAssemblyPath(helper)
                    .GetType("SmapiSwitch.Detours", throwOnError: true)!;
                BootMark("installing Harmony support");
                detours.GetMethod("Install")!.Invoke(null, new object[] { (Action<string>)(m => Log("SmapiSwitch: " + m)) });
            }

            string gamePath = Path.Combine(Dir, smapi ? "StardewModdingAPI.dll" : "Stardew Valley.dll");
            Assembly game;
            try
            {
                game = System.Runtime.Loader.AssemblyLoadContext.Default.LoadFromAssemblyPath(gamePath);
            }
            catch (Exception e)
            {
                Log($"LoadFromAssemblyPath(\"{gamePath}\") failed ({e.GetType().Name}: {e.Message}); loading it from bytes");
                using var stream = File.OpenRead(gamePath);
                game = System.Runtime.Loader.AssemblyLoadContext.Default.LoadFromStream(stream);
            }
            Log($"entry assembly {game.FullName} from \"{game.Location}\"");
            var main = game.EntryPoint ?? throw new MissingMethodException("Stardew Valley.dll has no entry point");
            Log($"calling {main.DeclaringType?.FullName}.{main.Name}");
            BootMark(smapi ? "starting SMAPI" : "starting the game");
            object? result = main.Invoke(null, main.GetParameters().Length == 0 ? null : new object[] { Array.Empty<string>() });
            Log($"{main.Name} returned {result ?? "(void)"}. DONE");
            return result is int code ? code : 0;
        }
        catch (Exception e)
        {
            Log("FATAL: " + (e is TargetInvocationException { InnerException: { } inner } ? inner : e));
            return 1;
        }
    }
}
