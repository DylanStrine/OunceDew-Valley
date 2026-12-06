// SPDX-License-Identifier: MIT
//
// The same small pieces of work, timed now and then on the main thread until a save is loaded. In
// runs where precompiling got stuck, later work (such as making save serializers) took many times
// longer than at the start; this shows whether, when and in what the game slows down.

using System.Diagnostics;
using System.Reflection;
using System.Runtime.CompilerServices;
using StardewModdingAPI;

namespace SwitchTweaks;

internal static class SpeedCheck
{
    private const int EverySeconds = 20, Limit = 30;
    private static long LastRun;
    private static int Runs;
    private static object? Sink;

    public static void RunIfDue(IMonitor monitor, string when)
    {
        if (Runs < Limit && Stopwatch.GetTimestamp() - LastRun >= EverySeconds * Stopwatch.Frequency)
            Run(monitor, when);
    }

    public static void Run(IMonitor monitor, string when)
    {
        if (Runs == 0)
            All(); // compile it and fill the caches first
        Runs++;
        var (math, memory, locks, attributes) = All();
        monitor.Log($"speed check ({when}): math {math:0.00} ms, allocating {memory:0.00} ms, locks {locks:0.00} ms, reflection {attributes:0.00} ms", LogLevel.Trace);
        LastRun = Stopwatch.GetTimestamp();
    }

    private static (double, double, double, double) All() => (Time(Math), Time(Allocate), Time(Locks), Time(Attributes));

    private static double Time(Action work)
    {
        long start = Stopwatch.GetTimestamp();
        work();
        return (Stopwatch.GetTimestamp() - start) * 1000.0 / Stopwatch.Frequency;
    }

    [MethodImpl(MethodImplOptions.NoInlining)]
    private static void Math()
    {
        uint x = 1;
        for (int i = 0; i < 1_000_000; i++)
            x = x * 1664525 + 1013904223;
        Sink = x;
    }

    private static void Allocate()
    {
        for (int i = 0; i < 20_000; i++)
            Sink = new byte[32];
    }

    private static void Locks()
    {
        object gate = new();
        for (int i = 0; i < 20_000; i++)
            lock (gate) { }
    }

    private static void Attributes()
    {
        foreach (FieldInfo field in typeof(StardewValley.Farmer).GetFields())
            Sink = field.GetCustomAttributes(inherit: false);
    }
}
