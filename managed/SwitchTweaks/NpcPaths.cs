// SPDX-License-Identifier: MIT
//
// Each night the game works out where every NPC walks the next day: about 1.8 s with a big mod pack. Its
// search (PathFindController.findPathForNPCSchedules) asks for the same tile's properties up to four times,
// each a handful of dictionary lookups, makes an object for each step, and looks through whole queues to see
// whether a step is already in one.
//
// This is the same search, step for step, so it finds the same paths. It asks about each tile once (with the
// game's own two checks, so mods' changes to those count), and keeps the rest in plain arrays.
// no_fast_paths.txt in the app folder turns this off.

using System.Reflection;
using HarmonyLib;
using Microsoft.Xna.Framework;

#if !PATH_TEST
using StardewModdingAPI;
using StardewValley;
using StardewValley.Pathfinding;
#endif

namespace SwitchTweaks;

#if !PATH_TEST
/// <summary>Uses <see cref="PathSearch"/> for the NPCs' daily paths.</summary>
internal static class NpcPaths
{
    private delegate bool IsBlocked(GameLocation location, int x, int y, Character? npc);
    private delegate int GetPreference(GameLocation location, int x, int y);

    private static IsBlocked? Blocked;
    private static GetPreference? Preference;

    [ThreadStatic] private static PathSearch? Search;

    public static void Install(Harmony harmony, IMonitor monitor)
    {
        if (File.Exists("/switch/stardew/no_fast_paths.txt"))
            return;
        const BindingFlags flags = BindingFlags.Static | BindingFlags.Public | BindingFlags.NonPublic;
        Type type = typeof(PathFindController);
        MethodInfo? method = type.GetMethod("findPathForNPCSchedules", flags, new[] { typeof(Point), typeof(Point), typeof(GameLocation), typeof(int), typeof(Character) });
        MethodInfo? blocked = type.GetMethod("isPositionImpassableForNPCSchedule", flags, new[] { typeof(GameLocation), typeof(int), typeof(int), typeof(Character) });
        MethodInfo? preference = type.GetMethod("getPreferenceValueForTerrainType", flags, new[] { typeof(GameLocation), typeof(int), typeof(int) });
        var directions = type.GetField("Directions", flags)?.GetValue(null) as sbyte[,];
        if (method == null || blocked == null || preference == null || directions == null || !directions.Cast<sbyte>().Select(d => (int)d).SequenceEqual(PathSearch.Directions))
        {
            monitor.Log("NPC paths: the game's search isn't the one known here; leaving it as it is.", LogLevel.Trace);
            return;
        }
        if (Harmony.GetPatchInfo(method)?.Transpilers.FirstOrDefault() is { } other)
        {
            monitor.Log($"NPC paths: {other.owner} changes the game's search; leaving it as it is.", LogLevel.Trace);
            return;
        }
        Blocked = (IsBlocked)Delegate.CreateDelegate(typeof(IsBlocked), blocked);
        Preference = (GetPreference)Delegate.CreateDelegate(typeof(GetPreference), preference);
        // last, so that other mods' prefixes still run, and can still take over
        harmony.Patch(method, prefix: new HarmonyMethod(typeof(NpcPaths), nameof(Prefix)) { priority = Priority.Last });
        monitor.Log("NPC paths: using the faster search.", LogLevel.Trace);
    }

    private static bool Prefix(Point startPoint, Point endPoint, GameLocation location, int limit, Character? npc, ref Stack<Point>? __result)
    {
        var layer = location.map.Layers[0];
        int width = layer.LayerWidth, height = layer.LayerHeight;
        if (!PathSearch.Fits(startPoint, endPoint, width, height))
            return true;
        // taken while it's in use, in case a mod's change to a tile check looks for a path itself
        PathSearch search = Search ?? new PathSearch();
        Search = null;
        bool done = search.Find(startPoint, endPoint, width, height, limit, (x, y) => Blocked!(location, x, y, npc), (x, y) => Preference!(location, x, y), out Stack<Point>? path);
        Search = search;
        if (!done)
            return true;
        __result = path;
        return false;
    }
}
#endif

/// <summary>The search itself, without the game.</summary>
internal sealed class PathSearch
{
    private struct Step
    {
        public int X, Y, Parent, Priority;
        public int NextInQueue;     // the step after it with the same priority
        public int NextOnTile;      // another step on the same tile
        public byte Length;         // the game uses a byte for this too, so it starts again after 255
        public bool Taken;
    }

    private const int Margin = 4;       // paths start and end at warps, which can be just outside the map
    private const int Below = 64, Above = 1024;

    private Step[] Steps = new Step[4096];
    private int Count, Lowest;
    private int[] Newest = Array.Empty<int>();      // a tile's newest step, plus 1
    private byte[] Known = Array.Empty<byte>();     // what's known of a tile:
    private const byte Blocked = 1, Free = 2, Closed = 4, HasPreference = 8;
    private int[] Preference = Array.Empty<int>();
    private int[] First = Array.Empty<int>(), Last = Array.Empty<int>(); // the queue of each priority, plus 1

    /// <summary>Whether this can do the search. If not, the game should.</summary>
    public static bool Fits(Point start, Point end, int width, int height)
    {
        return width > 0 && height > 0 && Near(start) && Near(end);

        bool Near(Point p) => p.X >= -2 && p.Y >= -2 && p.X < width + 2 && p.Y < height + 2;
    }

    /// <summary>Finds a path; check <see cref="Fits"/> first.</summary>
    /// <param name="path">The path, or null if there is none.</param>
    /// <returns>False if a tile's preference is far out of the usual range: the game should do the search.</returns>
    public bool Find(Point start, Point end, int width, int height, int limit, Func<int, int, bool> isBlocked, Func<int, int, int> preference, out Stack<Point>? path)
    {
        path = null;
        int stride = width + 2 * Margin, tiles = stride * (height + 2 * Margin), priorities = Below + Above + 2 * (width + height + 4 * Margin);
        if (this.Known.Length < tiles)
        {
            this.Known = new byte[tiles];
            this.Newest = new int[tiles];
            this.Preference = new int[tiles];
        }
        else
        {
            Array.Clear(this.Known, 0, tiles);
            Array.Clear(this.Newest, 0, tiles);
        }
        if (this.First.Length < priorities)
        {
            this.First = new int[priorities];
            this.Last = new int[priorities];
        }
        else
            Array.Clear(this.First, 0, priorities);
        this.Count = 0;
        this.Lowest = priorities;

        this.Add(start.X, start.Y, 0, -1, Math.Abs(end.X - start.X) + Math.Abs(end.Y - start.Y) + Below, Tile(start.X, start.Y));
        int lastX = start.X, lastY = start.Y;
        for (int done = 0; ;)
        {
            while (this.Lowest < priorities && this.First[this.Lowest] == 0)
                this.Lowest++;
            if (this.Lowest >= priorities)
                return true;
            int current = this.First[this.Lowest] - 1;
            this.First[this.Lowest] = this.Steps[current].NextInQueue;
            this.Steps[current].Taken = true;
            int x = this.Steps[current].X, y = this.Steps[current].Y;
            byte length = (byte)(this.Steps[current].Length + 1);
            if (x == end.X && y == end.Y)
            {
                path = new Stack<Point>();
                for (int i = current; i >= 0; i = this.Steps[i].Parent)
                    path.Push(new Point(this.Steps[i].X, this.Steps[i].Y));
                return true;
            }
            this.Known[Tile(x, y)] |= Closed;
            for (int direction = 0; direction < 4; direction++)
            {
                int nx = x + Directions[direction * 2], ny = y + Directions[direction * 2 + 1], tile = Tile(nx, ny);
                ref byte known = ref this.Known[tile];
                if ((known & Closed) != 0)
                    continue;
                if (nx != end.X || ny != end.Y)
                {
                    if (nx < 0 || ny < 0 || nx >= width || ny >= height)
                        continue;
                    if ((known & (Blocked | Free)) == 0)
                        known |= isBlocked(nx, ny) ? Blocked : Free;
                    if ((known & Blocked) != 0)
                        continue;
                }
                if ((known & HasPreference) == 0)
                {
                    this.Preference[tile] = preference(nx, ny);
                    known |= HasPreference;
                }
                int preferred = this.Preference[tile];
                if (preferred < 8 - Below || preferred > Above - 512)
                    return false;
                bool straight = (nx == x && nx == lastX) || (ny == y && ny == lastY);
                int priority = length + preferred + Math.Abs(end.X - nx) + Math.Abs(end.Y - ny) + (straight ? -2 : 0) + Below;
                if (!this.Waiting(tile, priority))
                    this.Add(nx, ny, length, current, priority, tile);
            }
            lastX = x;
            lastY = y;
            if (++done >= limit)
                return true;
        }

        int Tile(int tileX, int tileY) => (tileY + Margin) * stride + tileX + Margin;
    }

    /// <summary>The game's PathFindController.Directions.</summary>
    public static readonly int[] Directions = { -1, 0, 1, 0, 0, 1, 0, -1 };

    /// <summary>Whether a step onto this tile with this priority is already in its queue.</summary>
    private bool Waiting(int tile, int priority)
    {
        for (int i = this.Newest[tile] - 1; i >= 0; i = this.Steps[i].NextOnTile)
        {
            if (this.Steps[i].Priority == priority && !this.Steps[i].Taken)
                return true;
        }
        return false;
    }

    private void Add(int x, int y, byte length, int parent, int priority, int tile)
    {
        if (this.Count == this.Steps.Length)
            Array.Resize(ref this.Steps, this.Count * 2);
        int index = this.Count++;
        this.Steps[index] = new Step { X = x, Y = y, Parent = parent, Priority = priority, NextOnTile = this.Newest[tile] - 1, Length = length };
        this.Newest[tile] = index + 1;
        if (this.First[priority] == 0)
            this.First[priority] = index + 1;
        else
            this.Steps[this.Last[priority] - 1].NextInQueue = index + 1;
        this.Last[priority] = index + 1;
        if (priority < this.Lowest)
            this.Lowest = priority;
    }
}
