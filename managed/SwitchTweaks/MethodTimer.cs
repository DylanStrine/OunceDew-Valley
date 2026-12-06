// SPDX-License-Identifier: MIT
//
// Hitch attribution: times chosen game and mod methods on the main thread (Harmony prefix and
// postfix), so a hitch line can say which of them ran in that frame and for how long. The list
// is in config.json (TimedMethods, "Type:Method"; every overload of that name, ".ctor" for
// constructors); a method that isn't there (a mod not installed) is skipped.

using System.Diagnostics;
using System.Reflection;
using HarmonyLib;
using StardewModdingAPI;

namespace SwitchTweaks;

internal static class MethodTimer
{
    [ThreadStatic]
    private static bool IsMainThread;

    private static readonly System.Collections.Concurrent.ConcurrentDictionary<MethodBase, string> Names = new(); // read by timed methods while others are still being patched
    private static readonly Dictionary<string, (double ms, int calls)> ThisFrame = new();

    /// <summary>Mark the calling thread as the one whose calls are counted (the game's main thread).</summary>
    public static void SetMainThread() => IsMainThread = true;

    /// <summary>Patch the methods in the list (from any thread).</summary>
    public static void Install(string id, IEnumerable<string> specs, IMonitor monitor)
    {
        var harmony = new Harmony(id);
        var prefix = new HarmonyMethod(typeof(MethodTimer), nameof(Prefix)) { priority = Priority.First };
        var postfix = new HarmonyMethod(typeof(MethodTimer), nameof(Postfix)) { priority = Priority.Last };
        var patched = new List<string>();
        var missing = new List<string>();
        foreach (string spec in specs)
        {
            int colon = spec.LastIndexOf(':');
            Type? type = colon > 0 ? AccessTools.TypeByName(spec[..colon]) : null;
            string name = colon > 0 ? spec[(colon + 1)..] : "";
            if (type == null)
            {
                missing.Add(spec);
                continue;
            }
            const BindingFlags all = BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.Instance | BindingFlags.Static | BindingFlags.DeclaredOnly;
            IEnumerable<MethodBase> methods = name == ".ctor"
                ? type.GetConstructors(all)
                : type.GetMethods(all).Where(m => m.Name == name && !m.IsAbstract && !m.ContainsGenericParameters);
            string label = $"{type.Name}.{name}";
            bool any = false;
            foreach (MethodBase method in methods)
            {
                try
                {
                    harmony.Patch(method, prefix: prefix, postfix: postfix);
                    Names[method] = label;
                    any = true;
                }
                catch (Exception ex)
                {
                    monitor.Log($"Couldn't time {spec}: {ex.Message}", LogLevel.Trace);
                }
            }
            (any ? patched : missing).Add(spec);
        }
        monitor.Log($"Timing {patched.Count} methods for the hitch log{(missing.Count > 0 ? $" (not found: {string.Join(", ", missing)})" : "")}.", LogLevel.Trace);
    }

    private static void Prefix(out long __state)
    {
        __state = Stopwatch.GetTimestamp();
    }

    private static void Postfix(long __state, MethodBase __originalMethod)
    {
        if (!IsMainThread)
            return;
        double ms = (Stopwatch.GetTimestamp() - __state) * 1000.0 / Stopwatch.Frequency;
        string name = Names.TryGetValue(__originalMethod, out string? label) ? label : __originalMethod.Name;
        ThisFrame.TryGetValue(name, out var entry);
        ThisFrame[name] = (entry.ms + ms, entry.calls + 1);
    }

    /// <summary>The timed methods that ran since the last call (slowest first), and start again.</summary>
    public static List<(string name, double ms, int calls)> Take()
    {
        var result = ThisFrame.Select(p => (p.Key, p.Value.ms, p.Value.calls)).OrderByDescending(p => p.ms).ToList();
        ThisFrame.Clear();
        return result;
    }
}
