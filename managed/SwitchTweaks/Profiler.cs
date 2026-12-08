// SPDX-License-Identifier: MIT
//
// Reports for the host's sampling profiler (host/source-mg/profiler.c), with empty debug_logs.txt and
// profile.txt files in the app folder. Every 20 s, SMAPI's log gets where the main thread was: a call
// tree (time including what a method calls), the methods with the most time of their own, and the
// native addresses (offsets in stardew.elf; look them up with aarch64-none-elf-addr2line). While a save is
// open, it also keeps the samples from inside the things that make the game pause, for the whole session:
// those are too short to show in 20 s.

using System.Reflection;
using System.Runtime.InteropServices;
using System.Text;
using StardewModdingAPI;

namespace SwitchTweaks;

internal static class Profiler
{
    private const int Depth = 64, MaxSamples = 7000, Seconds = 20, MaxReports = 40;

    public static readonly bool Enabled = ModEntry.DebugLogs && File.Exists("/switch/stardew/profile.txt");

    [DllImport("Switch2Host", EntryPoint = "profile_start")]
    private static extern int Start();

    [DllImport("Switch2Host", EntryPoint = "profile_take")]
    private static extern int Take([Out] ulong[] samples, int max);

    [DllImport("Switch2Host", EntryPoint = "profile_method")]
    private static extern IntPtr Method(ulong pc);

    [DllImport("Switch2Host", EntryPoint = "profile_is_dynamic")]
    private static extern int IsDynamic(IntPtr method);

    [DllImport("Switch2Host", EntryPoint = "profile_name")]
    private static extern IntPtr Name(IntPtr method);

    [DllImport("Switch2Host", EntryPoint = "profile_offset")]
    private static extern long Offset(ulong pc);

    private static readonly Func<IntPtr, RuntimeMethodHandle>? FromIntPtr =
        typeof(RuntimeMethodHandle).GetMethod("FromIntPtr", BindingFlags.Public | BindingFlags.Static)?.CreateDelegate<Func<IntPtr, RuntimeMethodHandle>>();

    /// <summary>Methods the game pauses in: their names (Harmony's own copies only have the end of one), and what's in them so far.</summary>
    private static readonly (string Title, string Method, Node Tree)[] Pauses =
    {
        ("Content Patcher's updates (changing areas, every ten minutes)", "ContentPatcher.Framework.ScreenManager.UpdateContext", new Node()),
        ("the game's ten-minute update", "StardewValley.Game1.performTenMinuteClockUpdate", new Node()),
        ("arriving in an area", "StardewValley.Game1.onFadeToBlackComplete", new Node()),
        ("Automate looking for machines", "Pathoschild.Stardew.Automate.Framework.MachineGroupFactory", new Node()),
        ("Farm Type Manager at the start of the day", "FarmTypeManager.ModEntry.DayStarted", new Node()),
    };

    private static bool InSave;

    private sealed class Node
    {
        public int Count;
        public readonly Dictionary<string, Node> Children = new();
    }

    /// <summary>Call on the game's main thread.</summary>
    public static void Begin(IMonitor monitor)
    {
        try
        {
            int rc = Start();
            if (rc != 0)
            {
                monitor.Log($"The profiler didn't start: 0x{rc:x}", LogLevel.Warn);
                return;
            }
        }
        catch (Exception ex)
        {
            monitor.Log($"The profiler didn't start (it needs the stardew.nro made with this version): {ex.Message}", LogLevel.Warn);
            return;
        }
        new Thread(() =>
        {
            var samples = new ulong[Depth * MaxSamples];
            for (int i = 1; i <= MaxReports; i++)
            {
                Thread.Sleep(Seconds * 1000);
                try
                {
                    int count = Take(samples, MaxSamples);
                    if (count > 0)
                        monitor.Log(Report(samples, count), LogLevel.Trace);
                    InSave = Context.IsWorldReady; // from the next 20 s on: not the loading
                    if (i % 3 == 0 && InSave)
                        monitor.Log(PauseReport(), LogLevel.Trace);
                }
                catch (Exception ex)
                {
                    monitor.Log($"profile: failed: {ex}", LogLevel.Trace);
                }
            }
        })
        { IsBackground = true, Name = "SwitchTweaks profiler", Priority = ThreadPriority.BelowNormal }.Start();
    }

    private static string NameOf(IntPtr method)
    {
        if (IsDynamic(method) == 0 && FromIntPtr != null)
        {
            try
            {
                MethodBase? found = MethodBase.GetMethodFromHandle(FromIntPtr(method));
                if (found != null)
                    return $"{found.DeclaringType?.FullName}.{found.Name}";
            }
            catch
            {
                // in a generic type: only the plain name, below
            }
        }
        return "~" + (Marshal.PtrToStringUTF8(Name(method)) ?? "?");
    }

    private static string Report(ulong[] samples, int count)
    {
        var byPc = new Dictionary<ulong, string?>(); // null: native
        var byMethod = new Dictionary<IntPtr, string>();
        string? Lookup(ulong pc)
        {
            if (byPc.TryGetValue(pc, out string? name))
                return name;
            IntPtr method = Method(pc);
            if (method != IntPtr.Zero && !byMethod.TryGetValue(method, out name))
                byMethod[method] = name = NameOf(method);
            return byPc[pc] = name;
        }

        var root = new Node { Count = count };
        var self = new Dictionary<string, int>();
        var total = new Dictionary<string, int>();
        var native = new Dictionary<long, int>();
        var seen = new HashSet<string>();
        for (int s = 0; s < count; s++)
        {
            int start = s * Depth, depth = 0;
            while (depth < Depth && samples[start + depth] != 0)
                depth++;
            Node node = root;
            Node?[] inPause = new Node?[Pauses.Length];
            seen.Clear();
            string? last = null;
            for (int i = depth - 1; i >= 0; i--)
            {
                string? name = Lookup(samples[start + i]);
                if (name == null)
                    continue;
                last = name;
                if (seen.Add(name))
                    total[name] = total.GetValueOrDefault(name) + 1;
                if (!node.Children.TryGetValue(name, out Node? child))
                    node.Children[name] = child = new Node();
                child.Count++;
                node = child;
                for (int p = 0; InSave && p < Pauses.Length; p++)
                {
                    if (inPause[p] is { } parent)
                    {
                        if (!parent.Children.TryGetValue(name, out Node? next))
                            parent.Children[name] = next = new Node();
                        next.Count++;
                        inPause[p] = next;
                    }
                    else if (name.Contains(Pauses[p].Method))
                    {
                        Pauses[p].Tree.Count++;
                        inPause[p] = Pauses[p].Tree;
                    }
                }
            }
            bool inNative = Lookup(samples[start]) == null;
            string own = inNative ? $"[native] from {last ?? "?"}" : last!;
            self[own] = self.GetValueOrDefault(own) + 1;
            if (inNative)
            {
                long offset = Offset(samples[start]);
                native[offset] = native.GetValueOrDefault(offset) + 1;
            }
        }

        string Percent(int n) => $"{n * 100.0 / count,5:0.0}%";
        var text = new StringBuilder();
        text.Append($"profile: {count} samples in {Seconds} s | {Game1Where()}\n  tree (2% and up; steps with only one way on are left out):\n");
        int lines = 0;
        void Print(Node node, int level)
        {
            foreach (var (name, child) in node.Children.OrderByDescending(p => p.Value.Count))
            {
                if (child.Count * 50 < count || lines >= 160)
                    break;
                int biggest = child.Children.Count == 0 ? 0 : child.Children.Values.Max(c => c.Count);
                bool passThrough = biggest * 100 >= child.Count * 98;
                if (!passThrough)
                {
                    lines++;
                    text.Append("  ").Append(Percent(child.Count)).Append(' ').Append(' ', level * 2).Append(name).Append('\n');
                }
                Print(child, passThrough ? level : level + 1);
            }
        }
        Print(root, 0);
        text.Append("  own time:\n");
        foreach (var (name, n) in self.OrderByDescending(p => p.Value).Take(40))
            text.Append("  ").Append(Percent(n)).Append(' ').Append(name).Append('\n');
        text.Append("  with what they call:\n");
        foreach (var (name, n) in total.OrderByDescending(p => p.Value).Take(70))
            text.Append("  ").Append(Percent(n)).Append(' ').Append(name).Append('\n');
        text.Append("  native: ").Append(string.Join(" ", native.OrderByDescending(p => p.Value).Take(300).Select(p => $"{p.Key:x}:{p.Value}")));
        return text.ToString();
    }

    private static string PauseReport()
    {
        var text = new StringBuilder($"profile of the pauses, so far (a sample is {Seconds * 1000.0 / MaxSamples:0.0} ms; 2% and up):");
        foreach (var (title, _, tree) in Pauses)
        {
            text.Append($"\n  {title}: {tree.Count} samples");
            int lines = 0;
            void Print(Node node, int level)
            {
                foreach (var (name, child) in node.Children.OrderByDescending(p => p.Value.Count))
                {
                    if (child.Count * 50 < tree.Count || child.Count < 3 || lines >= 90)
                        break;
                    int biggest = child.Children.Count == 0 ? 0 : child.Children.Values.Max(c => c.Count);
                    bool passThrough = biggest * 100 >= child.Count * 98;
                    if (!passThrough)
                    {
                        lines++;
                        text.Append($"\n  {child.Count * 100.0 / tree.Count,5:0.0}% ").Append(' ', level * 2).Append(name);
                    }
                    Print(child, passThrough ? level : level + 1);
                }
            }
            Print(tree, 0);
        }
        return text.ToString();
    }

    private static string Game1Where()
    {
        try
        {
            return Context.IsWorldReady
                ? $"{StardewValley.Game1.currentLocation?.NameOrUniqueName}, menu {StardewValley.Game1.activeClickableMenu?.GetType().Name ?? "none"}"
                : $"game mode {StardewValley.Game1.gameMode}";
        }
        catch
        {
            return "?";
        }
    }
}
