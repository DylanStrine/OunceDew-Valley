// SPDX-License-Identifier: MIT
//
// Long sessions with a big mod pack ran out of memory though the game only used about 2.7 GiB: the
// garbage collector (GC) had 4.3 GiB of segments with the live objects spread over all of them, and
// never gave one back. The graphics memory took most of the rest. Once the GC was refused a new
// segment it did full collections (about 2 s each) all the time, until the game was as good as frozen.
//
// A compacting collection moves the objects together and gives the empty segments back. It takes a
// few seconds, so it's done when memory gets short and the screen is black anyway: going to bed, and
// the start of the day. If the GC was refused a segment, it's done right away.
// no_compact.txt in the app folder turns this off.

using System.Diagnostics;
using System.Runtime;
using System.Runtime.InteropServices;
using StardewModdingAPI;
using StardewModdingAPI.Events;

namespace SwitchTweaks;

internal static class Memory
{
    private const long MiB = 1 << 20;

    /// <summary>At night: only with less than this free...</summary>
    private const long RoomWanted = 2560 * MiB;

    /// <summary>...and if the GC holds at least this much more than is in use.</summary>
    private const long WorthIt = 768 * MiB;

    /// <summary>The GC's segments, other big blocks, room between them, free elsewhere (bytes), requests refused (host/source-mg/big_alloc.c).</summary>
    [DllImport("Switch2Host", EntryPoint = "memory_state")]
    private static extern unsafe void MemoryState(long* state);

    private static IMonitor? Monitor;
    private static readonly long[] State = new long[5];
    private static long LastRefused;
    private static long LastTime;       // Environment.TickCount64 of the last compaction; 0: none yet
    private static bool Helped = true;  // whether the last one gave a segment back
    private static long LastSpare;      // what the GC still held beyond what's in use, after it

    public static void Install(IModHelper helper, IMonitor monitor)
    {
        if (File.Exists("/switch/stardew/no_compact.txt"))
            return;
        Monitor = monitor;
        try
        {
            Read();
        }
        catch (Exception ex) when (ex is EntryPointNotFoundException or DllNotFoundException)
        {
            monitor.Log("Memory: this stardew.nro is too old for compacting.", LogLevel.Trace);
            return;
        }
        helper.Events.GameLoop.DayEnding += (_, _) => AtNight("going to bed");
        helper.Events.GameLoop.DayStarted += (_, _) => AtNight("start of the day");
        helper.Events.GameLoop.UpdateTicked += OnUpdateTicked;
    }

    private static unsafe void Read()
    {
        fixed (long* p = State)
            MemoryState(p);
    }

    private static void OnUpdateTicked(object? sender, UpdateTickedEventArgs e)
    {
        if (!e.IsMultipleOf(30))
            return;
        Read();
        // not more than once a minute, and if it didn't help, not for a while: the GC then does
        // a full collection of its own whenever it's refused, and another each minute only adds to the freezes
        if (State[4] != LastRefused && (LastTime == 0 || Environment.TickCount64 - LastTime > (Helped ? 60000 : 1200000)))
            Compact("the GC was refused memory");
    }

    private static void AtNight(string when)
    {
        Read();
        long spare = State[0] - GC.GetTotalMemory(false);
        bool refused = State[4] != LastRefused;
        if (refused || (State[2] + State[3] < RoomWanted && spare >= WorthIt && (LastTime == 0 || spare >= LastSpare + WorthIt / 2)))
            Compact(when);
    }

    private static void Compact(string why)
    {
        long held = State[0], live = GC.GetTotalMemory(false), room = State[2] + State[3], refused = State[4] - LastRefused;
        var timer = Stopwatch.StartNew();
        GCSettings.LargeObjectHeapCompactionMode = GCLargeObjectHeapCompactionMode.CompactOnce;
        GC.Collect(2, GCCollectionMode.Forced, blocking: true, compacting: true);
        long ms = timer.ElapsedMilliseconds;
        Read();
        long liveNow = GC.GetTotalMemory(false);
        LastRefused = State[4];
        Helped = held - State[0] >= 64 * MiB;
        LastTime = Environment.TickCount64;
        LastSpare = State[0] - liveNow;
        Monitor?.Log($"Memory compacted in {ms} ms ({why}): the GC holds {held / MiB} -> {State[0] / MiB} MiB, in use {live / MiB} -> {liveNow / MiB} MiB, free {room / MiB} -> {(State[2] + State[3]) / MiB} MiB, other big blocks {State[1] / MiB} MiB, refused {refused}x before.", LogLevel.Trace);
    }
}
