// SPDX-License-Identifier: MIT
//
// The game's ten-minute update calls performTenMinuteUpdate on every location in one frame: with
// SVE and Ridgeside that's 301 locations and 60-150 ms on the console, a stutter every 7 s or
// so. Here the player's own location still updates at once; the others are queued and updated a
// few per frame (a small time budget each frame), all within a second or two. Anything still
// queued is finished before the next ten-minute update, a warp into that location, the day
// ending or a save. Single-player only, and off unless spread_ten_minute.txt is in the game folder: single
// locations with many NPCs take 15-45 ms, so it made several stutter frames in a row.

using System.Diagnostics;
using System.Reflection;
using System.Reflection.Emit;
using HarmonyLib;
using StardewModdingAPI;
using StardewValley;

namespace SwitchTweaks;

internal static class TenMinuteSpreader
{
    private const double BudgetMs = 3;

    private static readonly Queue<(GameLocation location, int time)> Pending = new();
    private static IMonitor? Monitor;
    private static int Deferred, Spread, FlushedEarly;
    private static readonly MethodInfo Target = AccessTools.Method(typeof(GameLocation), nameof(GameLocation.performTenMinuteUpdate), new[] { typeof(int) });

    public static bool Install(Harmony harmony, IMonitor monitor)
    {
        Monitor = monitor;
        // the loop is in a compiler-made method of Game1 (a lambda in performTenMinuteClockUpdate)
        var candidates = typeof(Game1).GetNestedTypes(BindingFlags.NonPublic | BindingFlags.Public).Append(typeof(Game1))
            .SelectMany(t => t.GetMethods(BindingFlags.Instance | BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic | BindingFlags.DeclaredOnly))
            .Where(m => m.Name.Contains("performTenMinuteClockUpdate") && !m.IsAbstract)
            .ToList();
        int patched = 0;
        foreach (MethodInfo method in candidates)
        {
            List<CodeInstruction> code;
            try
            {
                code = PatchProcessor.GetOriginalInstructions(method);
            }
            catch
            {
                continue;
            }
            if (!code.Any(i => (i.opcode == OpCodes.Callvirt || i.opcode == OpCodes.Call) && Equals(i.operand, Target)))
                continue;
            harmony.Patch(method, transpiler: new HarmonyMethod(typeof(TenMinuteSpreader), nameof(Transpile)));
            patched++;
        }
        harmony.Patch(AccessTools.Method(typeof(Game1), nameof(Game1.performTenMinuteClockUpdate)), prefix: new HarmonyMethod(typeof(TenMinuteSpreader), nameof(FlushAllPrefix)));
        harmony.Patch(AccessTools.Method(typeof(GameLocation), nameof(GameLocation.resetForPlayerEntry)), prefix: new HarmonyMethod(typeof(TenMinuteSpreader), nameof(FlushLocationPrefix)));
        monitor.Log(patched > 0 ? $"Spreading the ten-minute location updates over frames ({patched} method patched)." : "Couldn't find the ten-minute location loop; not spreading it.", LogLevel.Trace);
        return patched > 0;
    }

    private static IEnumerable<CodeInstruction> Transpile(IEnumerable<CodeInstruction> instructions)
    {
        MethodInfo dispatch = AccessTools.Method(typeof(TenMinuteSpreader), nameof(Dispatch));
        foreach (CodeInstruction instruction in instructions)
        {
            if ((instruction.opcode == OpCodes.Callvirt || instruction.opcode == OpCodes.Call) && Equals(instruction.operand, Target))
                yield return new CodeInstruction(OpCodes.Call, dispatch).WithLabels(instruction.labels).WithBlocks(instruction.blocks);
            else
                yield return instruction;
        }
    }

    /// <summary>Instead of location.performTenMinuteUpdate(time).</summary>
    public static void Dispatch(GameLocation location, int time)
    {
        if (!Context.IsWorldReady || Game1.IsMultiplayer || Context.IsSplitScreen || location == Game1.currentLocation || location?.NameOrUniqueName == Game1.currentLocation?.NameOrUniqueName)
        {
            location?.performTenMinuteUpdate(time);
            return;
        }
        Pending.Enqueue((location!, time));
        Deferred++;
    }

    /// <summary>Some queued updates, within the frame's budget (at least one).</summary>
    public static void OnUpdateTicked()
    {
        if (Pending.Count == 0)
            return;
        long start = Stopwatch.GetTimestamp();
        do
        {
            Run(Pending.Dequeue());
            Spread++;
        }
        while (Pending.Count > 0 && (Stopwatch.GetTimestamp() - start) * 1000.0 / Stopwatch.Frequency < BudgetMs);
    }

    /// <summary>Everything still queued, now.</summary>
    public static void FlushAll()
    {
        while (Pending.Count > 0)
        {
            Run(Pending.Dequeue());
            FlushedEarly++;
        }
    }

    public static string Summary() => $"Ten-minute updates: {Deferred} spread over frames, {FlushedEarly} finished early.";

    private static void Run((GameLocation location, int time) entry)
    {
        try
        {
            entry.location.performTenMinuteUpdate(entry.time);
        }
        catch (Exception ex)
        {
            Monitor?.Log($"Ten-minute update for {entry.location?.NameOrUniqueName} failed: {ex}", LogLevel.Error);
        }
    }

    private static void FlushAllPrefix() => FlushAll();

    private static void FlushLocationPrefix(GameLocation __instance)
    {
        if (Pending.Count == 0 || !Pending.Any(p => p.location == __instance))
            return;
        // keep the order: everything up to and including this location's update
        while (Pending.Count > 0)
        {
            var entry = Pending.Dequeue();
            Run(entry);
            FlushedEarly++;
            if (entry.location == __instance && !Pending.Any(p => p.location == __instance))
                break;
        }
    }
}
